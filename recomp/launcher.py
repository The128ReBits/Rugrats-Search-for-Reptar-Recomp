"""Babygames: Rugrats Recomps. Installer, launcher and settings editor for the native ports (today: Rugrats: Search
for Reptar; each game has its own page, see GAMES).

Run it with no arguments for the window:      python -I recomp/launcher.py
Install without the window:                   python -I recomp/launcher.py --install <disc.bin|.cue|.chd> [--dir DIR] [--cc clang] [--copy-disc]
Shortcut / Steam / uninstall:                 python -I recomp/launcher.py --shortcut [--shortcut-at X.lnk] | --steam | --uninstall [--purge]
Check the settings table against the game:    python -I recomp/launcher.py --check
Mods:                                         --list-mods | --add-mod <zip|folder> [--replace] | --validate-mod <folder>
RetroAchievements (casual):                   --ra-login <user> (asks for the password) | --ra-logout | --ra-status
TempleOS Edition download only (VMware):       --templeos [--dir DIR]   (builds it when needed, then starts it)
RecompLauncher setup step (no window):        --prepare [--game=<disc>] --dir=<folder>   (see recomplauncher.json)
RecompLauncher Play:                          --play --dir=<folder> [game args]   (starts <folder>/Rugrats.exe)
Double-click start:                           Launcher.bat in the repo root

Install = check the SHA1 of YOUR disc image, build Rugrats.exe from it (recomp/build.py) and put it in the
install folder with a rugrats.ini. Nothing from the game ships with this program.
"""
import argparse
import base64
import ctypes
import hashlib
import json
import math
import os
import queue
import re
import shutil
import struct
import subprocess
import sys
import threading
import urllib.error
import urllib.parse
import urllib.request
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "tools"))
import regions  # noqa: E402
# The TempleOS Edition is a download of its own (make_bundle.py --templeos writes this file into it). Without the file,
# in the normal download and in a source checkout, the launcher shows nothing of it.
TOS_EDITION = os.path.isfile(os.path.join(HERE, "templeos", "edition.txt"))
if TOS_EDITION:
    sys.path.insert(0, os.path.join(HERE, "templeos"))
    import tos_play  # noqa: E402

APP = "Rugrats: Search for Reptar"
DISC_BYTES = max(r.size for r in regions.REGIONS)
TOOLCHAIN_URL = "https://github.com/mstorsjo/llvm-mingw/releases"
NO_WINDOW = 0x08000000  # CREATE_NO_WINDOW


# ---- launcher's own state (where the game was installed) -------------------------------------------------------
def cfg_path():
    p = os.environ.get("RUGRATS_LAUNCHER_CFG")
    if p:
        return p
    base = os.environ.get("LOCALAPPDATA") or os.path.expanduser("~")
    return os.path.join(base, "RugratsRecomp", "launcher.json")


def cfg_load():
    try:
        with open(cfg_path(), encoding="utf-8") as f:
            return json.load(f)
    except (OSError, ValueError):
        return {}


def cfg_save(c):
    os.makedirs(os.path.dirname(cfg_path()), exist_ok=True)
    with open(cfg_path(), "w", encoding="utf-8") as f:
        json.dump(c, f, indent=1)


def default_install_dir():
    base = os.environ.get("LOCALAPPDATA") or os.path.expanduser("~")
    return os.path.join(base, "RugratsRecomp", "game")


# ---- rugrats.ini: same Windows calls the game uses, so comments and unknown keys are kept -----------------------
_k32 = ctypes.windll.kernel32 if os.name == "nt" else None


def ini_int(path, sec, key, default):
    return _k32.GetPrivateProfileIntW(sec, key, int(default), path)


def ini_str(path, sec, key, default=""):
    buf = ctypes.create_unicode_buffer(2048)
    _k32.GetPrivateProfileStringW(sec, key, default, buf, 2048, path)
    return buf.value


def ini_has(path, sec, key):
    return ini_str(path, sec, key, "\x01") != "\x01"


def ini_set(path, sec, key, value):
    if not _k32.WritePrivateProfileStringW(sec, key, str(value), path):
        raise OSError(f"could not write {path}")


def ini_del(path, sec, key):
    """removes key from [sec] (no error if it is not there)"""
    _k32.WritePrivateProfileStringW(sec, key, None, path)


# ---- RetroAchievements login (casual mode only; the game: runtime/ra.c) ---------------------------------------------
# The launcher logs in once and writes the user name + login token to retroachievements.json next to rugrats.ini,
# the file the game's RetroAchievements library reads (ra.c; rugrats.ini keeps [retroachievements] user + enabled).
# The password is sent to RetroAchievements only, over HTTPS, and never stored. RUGRATS_RA_HOST (tests) points it at
# a local mock server.
RA_SEC = "retroachievements"
RA_CREDIT = "Powered by RetroAchievements (retroachievements.org)"


def ra_host():
    return os.environ.get("RUGRATS_RA_HOST", "https://retroachievements.org").rstrip("/")


def ra_user_agent():
    try:
        v = sys.getwindowsversion()
        osv = f"Windows NT {v.major}.{v.minor}.{v.build}"
    except AttributeError:
        osv = sys.platform
    return f"RugratsRecomp/1.0 ({osv}; launcher)"


def ra_login(user, password, timeout=20):
    """-> (user name as RetroAchievements spells it, token). Raises RuntimeError with a message for the user."""
    data = urllib.parse.urlencode({"r": "login2", "u": user, "p": password}).encode()
    req = urllib.request.Request(ra_host() + "/dorequest.php", data=data, headers={
        "User-Agent": ra_user_agent(), "Content-Type": "application/x-www-form-urlencoded"})
    try:
        with urllib.request.urlopen(req, timeout=timeout) as r:
            body = r.read()
    except urllib.error.HTTPError as e:   # a refused login comes back as 401 with a JSON reason
        body = e.read()
    except (urllib.error.URLError, OSError) as e:
        raise RuntimeError(f"Could not reach RetroAchievements: {getattr(e, 'reason', e)}")
    try:
        j = json.loads(body)
    except ValueError:
        raise RuntimeError("RetroAchievements sent an unexpected reply. Try again later.")
    if not j.get("Success") or not j.get("Token"):
        raise RuntimeError(j.get("Error") or "Login failed.")
    return j.get("User") or user, j["Token"]


RA_FILE = "retroachievements.json"


def ra_file(ini):
    return os.path.join(os.path.dirname(os.path.abspath(ini)), RA_FILE)


def ra_saved(ini):
    """-> (user, token) from retroachievements.json, else ("", "")"""
    try:
        with open(ra_file(ini), encoding="utf-8") as f:
            j = json.load(f)
        return str(j.get("user") or ""), str(j.get("token") or "")
    except (OSError, ValueError, AttributeError):
        return "", ""


def ra_save_login(ini, user, token):
    p = ra_file(ini)
    tmp = p + ".tmp"
    with open(tmp, "w", encoding="utf-8") as f:
        json.dump({"user": user, "token": token}, f, indent="\t")
    if os.name != "nt":
        os.chmod(tmp, 0o600)   # as the library writes it
    os.replace(tmp, p)
    ini_set(ini, RA_SEC, "user", user)
    ini_del(ini, RA_SEC, "token")   # older builds kept it here
    ini_del(ini, RA_SEC, "password")
    ini_set(ini, RA_SEC, "enabled", 1)


def ra_logout(ini):
    try:
        os.remove(ra_file(ini))
    except FileNotFoundError:
        pass
    ini_del(ini, RA_SEC, "token")
    ini_del(ini, RA_SEC, "password")
    ini_set(ini, RA_SEC, "enabled", 0)


def ra_state(ini):
    """-> (user or "", logged in, enabled)"""
    if not ini or not os.path.exists(ini):
        return "", False, False
    user, token = ra_saved(ini)
    if not token:   # an older build's login, moved to retroachievements.json when the game starts
        user, token = ini_str(ini, RA_SEC, "user"), ini_str(ini, RA_SEC, "token")
    return user or ini_str(ini, RA_SEC, "user"), bool(token), ini_int(ini, RA_SEC, "enabled", 0) != 0


INI_TEMPLATE = """[game]
; Your Rugrats: Search for Reptar disc image. Only read, never written.
disc=

[video]
; Everything here can be changed in the launcher's Settings tab, or in game with F1.
; 1 = 16:9 widescreen, 0 = original 4:3
widescreen=1
; widescreen: 1 = menus/HUD/text stretched to 16:9, 0 = kept at 4:3 (GPU renderer)
stretch2d=1
; window size = multiple of 320x240
scale=3
fullscreen=0
; gameplay frame rate. 60/75/100/150 are perfectly even.
fps=60
vsync=1
; internal resolution 1..9 (4 is about 1080p, 9 is 4K)
internal=2
; virtual PS1 CPU multiplier
overclock=4
; 1 = game time follows real time (needed above 60 fps)
realtime_step=1

[audio]
volume=100

[input]

[discord]
enabled=1
"""

# ---- settings table: mirrors menu_items[] in runtime/host_win32.c (run --check after changing either) -----------
BOOL = [0, 1]
OFF_ON = ["Off", "On"]
VOL = list(range(0, 101, 10))


def _pct(v):
    return f"{v}%"


def _res(v):
    tag = {9: "4K", 6: "1440p", 4: "~1080p"}.get(v)
    return f"{v}x  ({tag})" if tag else f"{v}x  ({320 * v} x {240 * v})"


def _golf(v):
    return "Uncorrected" if v <= 0 else "100% (PS1)" if v == 100 else f"{v}%"


# (tab, label, section, key, default, values, names or formatter, hint)
SETTINGS = [
    ("Display", "Window size", "video", "scale", 3, [1, 2, 3, 4, 5, 6], lambda v: f"{v}x  ({240 * v} lines)",
     "Window size in windowed mode (multiple of the PS1's 320x240)."),
    ("Display", "Fullscreen", "video", "fullscreen", 0, BOOL, OFF_ON, "Borderless fullscreen. In game: F11 or Alt+Enter."),
    ("Display", "Widescreen", "video", "widescreen", 1, [0, 1, 3, 2], ["Off", "16:9", "21:9", "Fill screen"],
     "A wider view of the 3D world, not a stretched one. Fill screen matches the screen's shape, up to 21:9. "
     "Stretch 2D picks how menus, HUD and text are shown (Off looks best at 21:9)."),
    ("Display", "Stretch 2D", "video", "stretch2d", 1, BOOL, OFF_ON,
     "On: menus, HUD and text fill the wide screen (stretched). Off: they keep their original 4:3 shape, centred (GPU renderer)."),
    ("Display", "Frame rate", "video", "fps", 60, [60, 75, 100, 120, 144, 150, 165, 240], lambda v: f"{v} fps",
     "Gameplay frame rate. 60, 75, 100 and 150 give perfectly even motion."),
    ("Display", "VSync", "video", "vsync", 1, BOOL, OFF_ON,
     "On: no tearing; locks to the display when it runs at the frame rate. Off: lowest lag, G-Sync/FreeSync."),
    ("Video", "Internal resolution", "video", "internal", 2, list(range(1, 10)), _res,
     "Sharper 3D and 2D. 4x is about 1080p, 6x 1440p, 9x 4K. Cheap on the GPU renderer; CPU renderer: above 4x needs a strong CPU."),
    ("Video", "Renderer", "video", "renderer", 1, BOOL, ["CPU", "GPU (D3D11)"],
     "GPU: the graphics card draws the picture (fast at any resolution). CPU: drawn on the processor (old path)."),
    ("Video", "FPS counter", "video", "fps_counter", 0, BOOL, OFF_ON, "Shows the frames per second, top-right. In game: F3."),
    ("Video", "Filter", "video", "smooth", 0, BOOL, ["Sharp", "Smooth"],
     "Sharp keeps the original pixels. Smooth blurs them when scaled up."),
    ("Video", "Anti-aliasing", "video", "aa", 1, [0, 1, 2], ["Off", "Downsample", "Downsample + FXAA"],
     "Downsample: internal resolution above the window is averaged down (smooth edges; try 9x). FXAA also smooths edges (slight blur)."),
    ("Video", "Anisotropic filtering", "video", "aniso", 16, [1, 2, 4, 8, 16], ["Off", "2x", "4x", "8x", "16x"],
     "Far and slanted floors and walls stop shimmering: squeezed textures are averaged. Close-up texels stay sharp. GPU renderer."),
    ("Video", "MSAA", "video", "msaa", 1, [1, 2, 4, 8], ["Off", "2x", "4x", "8x"],
     "Smooth polygon edges by multisampling (GPU renderer). Uses a lot of video memory at high internal resolution (4x at 9x: ~2 GB)."),
    ("Video", "Ambient occlusion", "video", "ao", 0, [0, 1, 2], ["Off", "Soft", "Strong"],
     "Soft shadows in corners and where things touch the floor or a wall. The original has none. GPU renderer, needs Renderer Fixes."),
    ("Video", "Dithering", "video", "dither", 1, [1, 0, 2], ["Original", "Off", "Off + full colour"],
     "Removes the PS1's checkered dither pattern. Full colour also removes colour banding (GPU renderer)."),
    ("Video", "Sub-pixel 3D", "video", "subpixel", 1, [0, 1, 2], ["Off", "Near only", "On"],
     "Smooth 3D (no wobble). Near only: far scenery stays on whole pixels, so its seams stay shut. Off: original."),
    ("Video", "Frame overlap", "video", "overlap", 0, BOOL, OFF_ON,
     "On: at 2x-4x each frame is shown one frame later so the render threads keep working. More fps, +1 frame lag."),
    ("Video", "Perspective textures", "video", "perspective", 1, BOOL, OFF_ON,
     "On: textures on walls and floors stay straight. Needs Renderer Fixes. Off: original."),
    ("Video", "Renderer Fixes", "video", "render_fixes", 1, BOOL, OFF_ON,
     "Objects stay hidden behind nearer walls; doubled faces no longer flicker; a model's solid parts hide its parts "
     "behind them; props right at the camera keep their faces up to the screen edge. Off: original."),
    ("Audio", "Volume", "audio", "volume", 100, VOL, _pct, "Master volume."),
    ("Audio", "Music", "audio", "music", 100, VOL, _pct, "Background music."),
    ("Audio", "Sound effects", "audio", "sfx", 100, VOL, _pct, "Effects and ambient sounds."),
    ("Audio", "Dialogue", "audio", "dialogue", 100, VOL, _pct,
     "Spoken lines in play and in-game cutscenes. Movies follow only the master volume."),
    ("Audio", "Chatter Frequency", "audio", "chatter", 0, [0, 1, 2, 3], ["Original", "Less often", "Rarely", "Off"],
     "How often the babies say random lines while you play. Cutscenes are not affected."),
    ("Audio", "Restored Lines", "audio", "voice_restore", 1, BOOL, OFF_ON,
     "On: lines the game recorded but never plays come back: in random chatter (unheard first, then repeating), the deli clerks in the pie gallery, Phil's trike target landing."),
    ("Audio", "Unused Hub Lines", "audio", "voice_hub", 1, BOOL, OFF_ON,
     "On: in the house between levels, Tommy now and then says one of his unused lines (needs Restored Lines On)."),
    ("Audio", "Golf Reactions", "audio", "voice_golf", 1, BOOL, OFF_ON,
     "On: mini golf babies react to hole in one, birdie, bogey and over par, and sometimes while the ball rolls. Off: original."),
    ("Audio", "Reptar Bar Sound", "audio", "bar_roar", 1, [1, 0, 2], ["Chime + roar", "Chime only", "Off"],
     "The sound when you pick up a Reptar bar: the original chime and roar, the chime alone, or nothing."),
    ("Audio", "Note Fade-out", "audio", "note_fade", 1, BOOL, OFF_ON,
     "On: music notes the game cuts off instantly fade out over a few milliseconds instead (removes the clicks)."),
    ("Audio", "Cutscene Music", "audio", "cine_music", 1, BOOL, ["Original", "Fixed"],
     "Fixed: when one cutscene follows another (end of Chuckie's Glasses), the level music stops as it should; "
     "a hint text no longer silences music that is just changing (7 Voyages of Cynthia's sewer exit). Original: as on the disc."),
    ("Game/Input", "Real-time game step", "video", "realtime_step", 1, BOOL, OFF_ON,
     "Game time follows real time. Needed for correct speed above 60 fps."),
    ("Game/Input", "CPU overclock", "video", "overclock", 4, [1, 2, 3, 4, 6, 8], lambda v: f"{v}x", "Virtual PS1 CPU speed."),
    ("Game/Input", "Golf aim speed", "game", "golf_aim", 100, [0, 25, 50, 75, 100, 150, 200], _golf,
     "How fast left/right turns the aim in the golf holes, same at any frame rate. Uncorrected: faster at higher fps."),
    ("Game/Input", "Skip intro", "game", "skip_intro", 0, BOOL, OFF_ON,
     "Boot straight to the title: skips the legal screen and logo movies."),
    ("Game/Input", "Skip scenes with", "game", "skip_scenes", 1, BOOL, ["Triangle", "Triangle, X, Start"],
     "The buttons that end a story scene. The original only takes Triangle."),
    ("Game/Input", "Discord status", "discord", "enabled", 1, BOOL, OFF_ON,
     "Shows the game and the current level in your Discord profile (Discord desktop app must be running)."),
    ("Game/Input", "Save slot", "game", "slot", 1, [1, 2, 3, 4], None, "Slot for quick save / quick load. In game: F6 next slot."),
    ("Game/Input", "Dump textures", "textures", "dump", 0, BOOL, OFF_ON,
     "For texture pack makers: every texture the game draws is saved once as a PNG named for packs, in "
     "textures_dump next to the game (GPU renderer). See MODDING.md."),
    ("Game/Input", "Analog Movement", "input", "analog_move", 1, BOOL, OFF_ON,
     "On: the left stick moves in any direction, and a light push walks slower. "
     "Off: the left stick acts as the d-pad (8 directions, original)."),
    ("Game/Input", "Right-stick camera", "input", "rstick_camera", 1, [0, 1, 2], ["Off", "On", "On, auto-center"],
     "Right stick (or J/L/I/K) turns the camera around the player. Auto-center: drifts back behind when released."),
    ("Game/Input", "Camera up/down", "input", "rstick_invert", 0, BOOL, ["Normal", "Inverted"],
     "Normal: stick up looks up. Inverted: stick up looks down."),
    ("Enhancements", "Extended View Distance", "video", "view_ext", 2, [0, 1, 2, 3], ["Off", "Short", "Medium", "Full"],
     "Hedge maze and Reptar 2010: how far rooms seen over walls are drawn. Lower = fewer polygons, faster; far parts can then be missing. Off: original."),
    ("Enhancements", "Smooth Cutscenes", "video", "cut_smooth", 1, BOOL, OFF_ON,
     "On: in-engine cutscenes run at your frame rate (motion blended between the disc's 18.75 steps per second). Off: original 18.75 fps."),
    ("Enhancements", "First Person Camera", "input", "first_person", 0, BOOL, OFF_ON,
     "On: the camera sits at the player's eye level; the right stick (J L I K) looks around and turns the player, "
     "so a throw goes where you look; a held toy shows in the corner; looking down shows the body. Cutscenes and the game's fixed cameras keep "
     "the normal view."),
    ("Enhancements", "First Person Limbs", "input", "fp_limbs", 0, BOOL, ["Hidden", "Shown"],
     "First Person Camera only. Hidden: looking down shows the torso and diaper, no arms or legs. "
     "Shown: the arms and legs are drawn too (the head always stays hidden). Cutscenes always show the whole body."),
    ("Enhancements", "Override Camera", "input", "rcam_override", 0, BOOL, OFF_ON,
     "On: the right-stick camera also works in levels where it is normally off (Touchdown Tommy)."),
    ("Enhancements", "Wall Bonk", "game", "wall_bonk", 1, BOOL, OFF_ON,
     "On: walking into a wall bonks (sound, short loss of control). Off: you just stop at the wall."),
    ("Enhancements", "Walk After Shooting", "game", "shot_walk", 1, BOOL, ["Original", "Fixed"],
     "Fixed: after firing while walking, the walk animation goes back to normal speed. Original: it stays double speed."),
    ("Enhancements", "Circus Jump Carryover", "game", "circus_jump", 1, BOOL, ["Original", "Fixed"],
     "Fixed: the extra-long jump from Circus Angelicus stays in that level. Original: after playing Circus Angelicus, jumps in every other level go much further until the game is restarted."),
    ("Enhancements", "\"Let There Be Light\" Fixes", "game", "light_fixes", 1, BOOL, ["Original", "Fixed"],
     "Fixed: the power is out in Let There Be Light, so the kitchen ceiling fan stands still and various objects that kept "
     "their daytime colours get night colours; hedges shed leaves instead of stray markers; the stair banister is whole "
     "as in the house; the garage windows show the night sky. Original: as on the disc."),
    ("Enhancements", "Cookie Race Fixes", "game", "cookie_fixes", 1, BOOL, ["Original", "Fixed"],
     "Fixed: Cookie Race's bathroom looks like the house's: the toilet gets its texture, the sink cabinet is back and "
     "the trash can and rug are where they belong; the cookie bowl and the tray beside it sit on the kitchen table instead of floating above it; the backyard cookie by Spike's doghouse sits on the race path. "
     "Applies when Cookie Race loads. Original: as on the disc."),
    ("Enhancements", "Minor Fixes", "game", "minor_fixes", 1, BOOL, ["Original", "Fixed"],
     "Fixed: characters the game moves (Spike, babies following you, Angelica, others) turn to face where they are going "
     "without walking in place; the living-room armchair's front no longer flickers; the stair banister has no gap at its "
     "top post and sits on the steps in every level; the bathroom ceiling in the house has no hall-coloured patch; the pulled-out kitchen drawer has a top (the floor no longer shows through it); the backyard flowers sit on the ground in Let There Be Light; the front room has the family portrait from Touchdown Tommy in every house level; the garage has Let There Be Light's garage door opener (ceiling box and door tracks) in Chuckie's Glasses, Egg Hunt and No More Cookies; a toy Tommy throws or sets down lands on the floor instead of sinking partly into it. Original: as on the disc."),
    ("Enhancements", "Hub World Enhancements", "game", "hub_world", 1, BOOL, OFF_ON,
     "On: the family room and garage behind the closed doors can be explored (from Chuckie's Glasses, read from "
     "your disc; the garage has its door opener from Let There Be Light), and the closet behind the front room's door stands open (from Touchdown Tommy), with the golf bag "
     "(Ice Cream Mountain) inside and a bedside table in its old corner; the toy chest in Tommy's room takes you "
     "to the Training Level (and you come back to it); "
     "Grandpa naps in his armchair, DiDi washes up, Stu types at the basement computer, Angelica sits under the "
     "backyard tree eating from her box of cookies, Phil and Lil sit in the sandbox scooping sand into the bucket "
     "and Chuckie and Susie kick a ball back and forth on the lawn; "
     "an alphabet block is back on the living room floor, the kitchen has Egg Hunt's third dining chair and high chair, and the playpen gate there opens and shuts. "
     "Applies when the house loads."),
    ("Enhancements", "Seasonal Decorations", "game", "seasonal", 1, BOOL, OFF_ON,
     "On: a Christmas tree with a few presents underneath stands in the house's living room (our own models, "
     "drawn by the game like its other furniture). Applies when the house loads."),
    ("Enhancements", "Egg Hunt Fixes", "game", "egg_fixes", 1, BOOL, ["Original", "Fixed"],
     "Fixed: the three bulbs over Egg Hunt's bathroom mirror get their texture instead of showing as green squares, "
     "the lamp over the kitchen table hangs as high as in the house, and the toys that can be picked up in the house (and the alphabet block) can be picked up too. "
     "Applies when Egg Hunt starts. Original: as on the disc."),
    ("Enhancements", "Angelica in Egg Hunt", "game", "egg_angelica", 1, BOOL, OFF_ON,
     "On: Egg Hunt is a contest. Angelica runs around the house and takes eggs too; her count is at the top right. The round "
     "ends when all eggs are taken or the time is up, and you win if you have more than she has. Off: original, find all 35."),
    ("Enhancements", "Minigolf Fixes", "game", "golf_fixes", 1, BOOL, ["Original", "Fixed"],
     "Fixed: in the mini golf cutscenes every baby's mouth moves when they talk or cheer (Chuckie joins in the group cheers); "
     "Cross jumps in the golf holes when standing or walking (not while lining up, hitting, or the ball is rolling). "
     "Original: as on the disc."),
    ("Enhancements", "Disable Stage Timers", "game", "no_timers", 0, BOOL, OFF_ON,
     "On: the countdown in Grandpa's Teeth, 7 Voyages of Cynthia, Mirrorland, Gold Rush and Egg Hunt stands still."),
    ("Enhancements", "Final Level Behavior", "game", "final_level", 1, BOOL, ["Default", "Enhanced"],
     "Enhanced: after the last puzzle piece you stay in the level; the TV in the house starts Reptar 2010. Default: straight on."),
]
TABS = ["Display", "Video", "Audio", "Game/Input", "Enhancements"]
# sub-heading drawn above a row, like the in-game menu's `section` field: label -> heading
SECTIONS = {"Frame overlap": "Fixes", "Volume": "Audio", "Chatter Frequency": "Fixes/Enhancements",
            "Real-time game step": "Game", "Right-stick camera": "Input"}

# ---- control bindings: mirrors bind_def[] / pb_* in runtime/host_win32.c ([bindings] in rugrats.ini) ------------
# (label, ini name, default Windows VK code, default controller button)
BINDINGS = [("Up", "up", 0x26, "up"), ("Down", "down", 0x28, "down"), ("Left", "left", 0x25, "left"),
            ("Right", "right", 0x27, "right"), ("Cross", "cross", ord("Z"), "cross"),
            ("Circle", "circle", ord("X"), "circle"), ("Square", "square", ord("A"), "square"),
            ("Triangle", "triangle", ord("S"), "triangle"), ("L1", "l1", ord("Q"), "l1"), ("R1", "r1", ord("E"), "r1"),
            ("L2", "l2", ord("1"), "l2"), ("R2", "r2", ord("3"), "r2"), ("Start", "start", 0x0D, "start"),
            ("Select", "select", 0x08, "select")]
PAD_BUTTONS = [("cross", "A / Cross"), ("circle", "B / Circle"), ("square", "X / Square"), ("triangle", "Y / Triangle"),
               ("l1", "LB / L1"), ("r1", "RB / R1"), ("l2", "LT / L2"), ("r2", "RT / R2"), ("select", "Back / Share"),
               ("start", "Start / Options"), ("up", "D-pad Up"), ("down", "D-pad Down"), ("left", "D-pad Left"),
               ("right", "D-pad Right")]
_KEY_NAMES = {0x26: "Up arrow", 0x28: "Down arrow", 0x25: "Left arrow", 0x27: "Right arrow", 0x0D: "Enter",
              0x08: "Backspace", 0x20: "Space", 0x10: "Shift", 0x11: "Ctrl", 0x12: "Alt", 0x2D: "Insert",
              0x2E: "Delete", 0x24: "Home", 0x23: "End", 0x21: "Page Up", 0x22: "Page Down", 0x14: "Caps Lock",
              0x13: "Pause"}


def key_reserved(vk):
    """Same keys the game refuses: Esc, Tab, F1-F12, J/L/I/K (camera)."""
    return vk in (0x1B, 0x09) or 0x70 <= vk <= 0x7B or vk in (ord("J"), ord("L"), ord("I"), ord("K")) or not 0 < vk < 255


def key_name(vk):
    if vk in _KEY_NAMES:
        return _KEY_NAMES[vk]
    if ord("A") <= vk <= ord("Z") or ord("0") <= vk <= ord("9"):
        return chr(vk)
    if 0x60 <= vk <= 0x69:
        return f"Num {vk - 0x60}"
    try:
        u = ctypes.windll.user32
        sc = u.MapVirtualKeyW(vk, 0)
        buf = ctypes.create_unicode_buffer(64)
        if sc and u.GetKeyNameTextW(sc << 16, buf, 64):
            return buf.value
    except (AttributeError, OSError):
        pass
    return f"Key {vk}"


def binding_swap(lst, i, v):
    """Give row i the value v; a row that had v gets row i's old value."""
    for o in range(len(lst)):
        if o != i and lst[o] == v:
            lst[o] = lst[i]
    lst[i] = v


def bindings_load(ini):
    """(keys, pads) per BINDINGS row, with the game's rules (bad values ignored, duplicates swapped away)."""
    keys = [b[2] for b in BINDINGS]
    pads = [b[3] for b in BINDINGS]
    for i, b in enumerate(BINDINGS):
        vk = ini_int(ini, "bindings", "key_" + b[1], b[2]) if ini else b[2]
        if not key_reserved(vk):
            binding_swap(keys, i, vk)
        pb = (ini_str(ini, "bindings", "pad_" + b[1]) if ini else "").lower()
        if pb in [p[0] for p in PAD_BUTTONS]:
            binding_swap(pads, i, pb)
    return keys, pads


# Free-text ini values that the in-game menu has no row for: (tab, label, section, key, allowed regex, hint).
# Empty: the Discord application ID is built into the game (discord.c); [discord] client_id stays an ini-only override.
TEXT_SETTINGS = []


def value_text(row, v):
    names = row[6]
    if callable(names):
        return names(v)
    if names and v in row[5]:
        return names[row[5].index(v)]
    return str(v)


def check_table():
    """Compare SETTINGS with the ini keys of menu_items[] in runtime/menu_items.h (shared by every host)."""
    src = open(os.path.join(HERE, "runtime", "menu_items.h"), encoding="utf-8").read()
    start = src.index("static MenuItem menu_items[]")
    body = src[start:src.index("\n};", start)]
    body = re.sub(r"#ifdef __ANDROID__\n.*?#(else|endif)", "", body, flags=re.S)   # phone-only rows: not on the PC
    game = set(re.findall(r'"(video|audio|input|game|discord|textures)",\s*"(\w+)"', body))
    mine = {(r[2], r[3]) for r in SETTINGS}
    for s, k in sorted(game - mine):
        print(f"missing in launcher: [{s}] {k}")
    for s, k in sorted(mine - game):
        print(f"not in the game's menu: [{s}] {k}")
    print("settings table matches" if game == mine else "settings table DIFFERS")
    return game == mine


# ---- install ----------------------------------------------------------------------------------------------------
class InstallError(Exception):
    pass


def is_chd(path):
    return path.lower().endswith(".chd")


def build_chd2bin(ccp, out_dir):
    """Compile recomp/tools/chd2bin.c (+ vendor/libchdr) with the installer's clang. Returns the exe path."""
    lib = os.path.join(HERE, "vendor", "libchdr")
    exe = os.path.join(out_dir, "chd2bin.exe" if os.name == "nt" else "chd2bin")
    os.makedirs(out_dir, exist_ok=True)
    cmd = [ccp, "-O2", "-w", "-I", os.path.join(lib, "include"), "-DWANT_RAW_DATA_SECTOR=1", "-DWANT_SUBCODE=1",
           "-DVERIFY_BLOCK_CRC=1", os.path.join(HERE, "tools", "chd2bin.c"), os.path.join(lib, "unity.c"),
           "-o", exe, "-s"] + (["-municode"] if os.name == "nt" else [])
    r = subprocess.run(cmd, capture_output=True, text=True, errors="replace",
                       creationflags=NO_WINDOW if os.name == "nt" else 0)
    if r.returncode or not os.path.isfile(exe):
        raise InstallError("Couldn't build the CHD unpacker with " + ccp + ":\n\n" + (r.stderr or r.stdout)[-1500:])
    return exe


def unpack_chd(chd, dest, ccp, log=print, progress=None):
    """Unpack the player's .chd into dest/disc/rugrats.bin and check its SHA1; returns that path. The .chd is only
    read. The unpacked copy goes to rugrats.bin.part first, so an older good copy stays until the new one checks out;
    a .part that fails is our own file and is removed (the player's .chd is kept)."""
    target = os.path.join(dest, "disc", "rugrats.bin")
    part = target + ".part"
    os.makedirs(os.path.dirname(target), exist_ok=True)
    free = shutil.disk_usage(os.path.dirname(target)).free
    if free < DISC_BYTES + (64 << 20):
        raise InstallError(f"Not enough free space in {dest} to unpack the CHD: it needs about "
                           f"{DISC_BYTES / 1e6:,.0f} MB, {free / 1e6:,.0f} MB are free.")
    log("Building the CHD unpacker...")
    tool = build_chd2bin(ccp, os.path.join(dest, "_build", "chd"))
    log("Unpacking the CHD into the install folder (about 600 MB)...")
    p = subprocess.Popen([tool, chd, part], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                         errors="replace", creationflags=NO_WINDOW if os.name == "nt" else 0)
    err = ""
    for line in p.stdout:
        if line.startswith("progress "):
            if progress:
                try:
                    progress(0.5 * float(line.split()[1]))
                except ValueError:
                    pass
        elif line.strip():
            err = line.strip()
    rc = p.wait()
    shutil.rmtree(os.path.dirname(tool), ignore_errors=True)
    try:
        os.rmdir(os.path.join(dest, "_build"))   # only when empty (install() builds there next)
    except OSError:
        pass
    if rc:
        if os.path.exists(part):
            os.remove(part)
        reason = (err[7:] if err.startswith("error: ") else err or f"exit code {rc}").replace("this CHD is", "it is")
        if rc == 3:
            raise InstallError(f"This CHD can't be used: {reason}.\n\nThe supported disc is one data track: make the "
                               "CHD from the Redump .cue of Rugrats: Search for Reptar, or pick the .bin / .cue.")
        raise InstallError(f"Couldn't unpack the CHD: {reason}.")
    log("Checking the unpacked disc image (SHA1)...")
    try:
        verify_disc(part, (lambda f: progress(0.5 + 0.5 * f)) if progress else None)
    except InstallError as e:
        os.remove(part)
        raise InstallError("Your CHD unpacks to a disc image that is not a supported one (the unpacked copy was "
                           "removed; your .chd is untouched).\n\n" + str(e))
    os.replace(part, target)
    return target


def resolve_disc(path):
    """A .cue points at its .bin; anything else is taken as the image itself."""
    path = os.path.abspath(path)
    if path.lower().endswith(".cue"):
        try:
            text = open(path, encoding="latin-1").read()
        except OSError as e:
            raise InstallError(f"Can't read {path}: {e}")
        m = re.search(r'FILE\s+"([^"]+)"', text, re.I)
        if not m:
            raise InstallError("That .cue file names no image file. Pick the .bin instead.")
        path = os.path.join(os.path.dirname(path), m.group(1))
    if not os.path.isfile(path):
        raise InstallError(f"File not found: {path}")
    return path


def verify_disc(path, progress=None):
    """The region (regions.py) of the disc image; raises InstallError unless it is one of the supported ones."""
    size = os.path.getsize(path)
    h = hashlib.sha1()
    done = 0
    try:
        with open(path, "rb") as f:
            while True:
                b = f.read(1 << 22)
                if not b:
                    break
                h.update(b)
                done += len(b)
                if progress:
                    progress(done / max(size, 1))
    except OSError as e:
        raise InstallError(f"Can't read the disc image: {e}")
    got = h.hexdigest()
    region = regions.by_sha1(got)
    if not region:
        same = next((r for r in regions.REGIONS if r.size == size), None)
        hint = f"\nIt has the size of the {same.name} disc, so it may be a bad or changed copy of it." if same else ""
        raise InstallError(
            "This is not a supported disc image.\n\n"
            "Needed: Rugrats: Search for Reptar as a single-track .bin (2352-byte sectors), or a CHD made from it, "
            f"of one of these discs:\n{regions.supported()}\n\n"
            f"SHA1 of your file: {got}{hint}\n\n"
            "Other revisions and converted images (PBP, ISO, ECM) won't work.")
    return region


def built_for(exe):
    """The region (regions.py) an installed game was built from: its boot program's name is in it (cdrom.c)."""
    try:
        with open(exe, "rb") as f:
            data = f.read()
    except OSError:
        return None
    return next((r for r in regions.REGIONS if r.boot.encode() + b"\0" in data), None)


def find_cc(hint=""):
    cands = [hint] if hint else []  # then the release bundle's own compiler, then PATH
    cands += [os.path.join(os.path.dirname(HERE), "toolchain", "bin", "clang.exe"), "clang",
              os.path.expanduser("~/.local/share/retcomm/toolchains/cmake-clang-v1/latest/bin/clang.exe")]
    for c in cands:
        p = shutil.which(c) or (c if os.path.isfile(c) else None)
        if p:
            return os.path.abspath(p)
    return None


def console_python():
    """python.exe even when the launcher itself runs under pythonw.exe."""
    exe = sys.executable
    if os.path.basename(exe).lower() == "pythonw.exe":
        alt = os.path.join(os.path.dirname(exe), "python.exe")
        if os.path.exists(alt):
            return alt
    return exe


def ansi_path(p):
    """The game reads rugrats.ini with the ANSI Windows calls. Returns a spelling of p that survives that
    (p itself, or its short 8.3 name), or "" when there is none."""
    for cand in (p, short_path(p)):
        try:
            cand.encode("mbcs")
            return cand
        except UnicodeEncodeError:
            pass
    return ""


def short_path(p):
    buf = ctypes.create_unicode_buffer(1024)
    n = _k32.GetShortPathNameW(p, buf, 1024) if _k32 else 0
    return buf.value if 0 < n < 1024 else p


def disc_for_ini(disc):
    p = ansi_path(disc)
    if not p:
        raise InstallError(
            "The disc image's path has characters the game can't read:\n" + disc +
            "\n\nTick 'Copy the disc image into the install folder', or move / rename the image so its path "
            "uses plain letters.")
    return p


def install(disc, dest, cc="", copy_disc=False, log=print, progress=None, remember=True, on_line=None):
    """Verify the disc, build the game from it, put Rugrats.exe + rugrats.ini in dest. Returns the exe path.
    A .chd is unpacked into dest/disc/rugrats.bin first (copy_disc is then implied: the game reads the .bin)."""
    disc = resolve_disc(disc)
    dest = os.path.abspath(dest)
    try:
        dest.encode("mbcs")
    except UnicodeEncodeError:
        raise InstallError("The install folder's path has characters the game can't read:\n" + dest +
                           "\n\nPick a folder whose path uses plain letters.")
    chd = is_chd(disc)
    if not copy_disc and not chd:
        disc_for_ini(disc)  # fail before the long steps, not after
    ccp = find_cc(cc)
    if not ccp:
        raise InstallError("No C compiler (clang) found.\n\nGet llvm-mingw (x86_64, ucrt) from\n" + TOOLCHAIN_URL +
                           "\nunpack it, and point 'Compiler' at its bin\\clang.exe.")
    log(f"Disc image: {disc}")
    os.makedirs(dest, exist_ok=True)
    if chd:
        disc = unpack_chd(disc, dest, ccp, log, progress)
        copy_disc = True
    else:
        log("Checking the disc image (SHA1)...")
        verify_disc(disc, progress)
    log("Disc image is the right version.")
    log(f"Compiler: {ccp}")
    tmp = os.path.join(dest, "_build")
    log("Building the game from your disc (takes a moment)...")
    cmd = [console_python(), "-I", os.path.join(HERE, "build.py"), disc, "--out", tmp, "--cc", ccp]
    p = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors="replace",
                         creationflags=NO_WINDOW if os.name == "nt" else 0)
    for line in p.stdout:
        if on_line:
            on_line(line)
        if line.strip() and not line.startswith("> "):  # skip the echoed command lines (very long)
            log("  " + line.rstrip())
    if p.wait():
        raise InstallError("The build failed. See the log above.")
    exe = os.path.join(dest, "Rugrats.exe")
    try:
        shutil.copyfile(os.path.join(tmp, "Rugrats.exe"), exe)
    except OSError as e:
        raise InstallError(f"Can't write {exe} (is the game still running?): {e}")
    if copy_disc:
        target = os.path.join(dest, "disc", "rugrats.bin")
        if os.path.normcase(target) != os.path.normcase(disc):
            log("Copying the disc image into the install folder...")
            os.makedirs(os.path.dirname(target), exist_ok=True)
            shutil.copyfile(disc, target + ".part")   # a copy cut short never looks like the disc
            os.replace(target + ".part", target)
            disc = target
    ini = os.path.join(dest, "rugrats.ini")
    if not os.path.exists(ini):
        with open(ini, "w") as f:
            f.write(INI_TEMPLATE)
    ini_set(ini, "game", "disc", disc_for_ini(disc))
    copy_example_mods(dest, log)
    shutil.rmtree(tmp, ignore_errors=True)
    if not remember:   # RecompLauncher keeps track of the game itself; nothing is written outside dest
        log(f"Installed: {exe}")
        return exe
    c = cfg_load()
    c["install_dir"] = dest
    if cc:
        c["cc"] = cc
    cfg_save(c)
    log(f"Installed: {exe}")
    return exe


# ---- RecompLauncher setup step (recomplauncher.json "prepare"): no window, progress lines on stdout -----------------
RL_MARK = ".recomplauncher-build"   # build key of the finished build; removed before a build, written after it


def build_key():
    """Changes whenever anything that goes into the build changes: every file of recomp/ (the recompiler, the
    runtime, the example mods). The disc is not in it: prepare() keeps its size next to the key."""
    h = hashlib.sha256()
    for d, dirs, names in os.walk(HERE):
        dirs[:] = sorted(x for x in dirs if x != "__pycache__")
        for n in sorted(names):
            p = os.path.join(d, n)
            h.update(os.path.relpath(p, HERE).replace(os.sep, "/").encode() + b"\0")
            with open(p, "rb") as f:
                h.update(hashlib.sha256(f.read()).digest())
    return h.hexdigest()


def prepare(game, dest):
    """Build the game into dest for RecompLauncher. game = the disc the player picked, or "" to rebuild from the
    copy kept in dest/disc (keeps_copy). Returns the exit code."""
    last = [-1.0, ""]

    def say(frac, text):
        if text == last[1] and frac - last[0] < 0.01 and frac < 1:
            return
        last[:] = [frac, text]
        print(f"progress {frac:.2f} {text}", flush=True)

    def wrong(reason, short=""):
        print(reason, flush=True)
        print("wrong-input game " + (short or " ".join(reason.split())), flush=True)
        return 1

    dest = os.path.abspath(dest)
    mark = os.path.join(dest, RL_MARK)
    kept = os.path.join(dest, "disc", "rugrats.bin")
    shutil.rmtree(os.path.join(dest, "_build"), ignore_errors=True)   # left by a cancelled run
    if os.path.exists(kept + ".part"):
        os.remove(kept + ".part")
    key = build_key()
    if game and os.path.isfile(game):   # another disc = another language: every region's image has its own size
        try:
            key += f" {os.path.getsize(resolve_disc(game))}"
        except InstallError:
            pass   # reported below
    try:
        was = open(mark, encoding="ascii").read().strip()
        done = was == key or was.split(" ")[0] == key   # no disc given: the one it was built from stays
    except OSError:
        done = False
    if done and os.path.isfile(os.path.join(dest, "Rugrats.exe")) and os.path.isfile(kept):
        say(1, "Already built")
        return 0
    disc = game or kept
    if not os.path.isfile(disc):
        return wrong("Your disc image is needed to build the game: pick your Rugrats: Search for Reptar "
                     ".bin, .cue or .chd.")
    say(0, "Checking your disc image")
    lines = [0]

    def on_line(line):
        if line.startswith("cc "):
            lines[0] += 1
            say(0.2 + 0.7 * (1 - 0.95 ** lines[0]), "Compiling the game")

    try:
        disc = resolve_disc(disc)
        if is_chd(disc):
            ccp = find_cc()
            if not ccp:
                print("No C compiler (clang) found next to the launcher.", flush=True)
                return 1
            disc = unpack_chd(disc, dest, ccp, log=lambda s: print(s, flush=True),
                              progress=lambda f: say(0.15 * f, "Unpacking and checking your CHD"))
        else:
            verify_disc(disc, lambda f: say(0.15 * f, "Checking your disc image"))
    except InstallError as e:
        if not game:
            print(e, flush=True)
            return 1
        return wrong(str(e), "This isn't a supported disc image: Rugrats: Search for Reptar, any of its seven releases, "
                             "as its single-track .bin (or the .cue beside it) or a CHD made from it. Changed copies, "
                             "PBP and ISO don't work.")
    if os.path.exists(mark):   # from here on a cut-short build must not look finished
        os.remove(mark)
    say(0.18, "Translating the game's code to C")
    try:
        install(disc, dest, copy_disc=True, remember=False, on_line=on_line,
                log=lambda s: print(s, flush=True), progress=None)
    except InstallError as e:
        print(e, flush=True)
        return 1
    with open(mark, "w", encoding="ascii") as f:
        f.write(key + "\n")
    say(1, "Built")
    return 0


def play(argv):
    """RecompLauncher's Play: start the built Rugrats.exe in --dir=<folder>, pass the other arguments on, wait and
    return its exit code. 2 = nothing built there (recomplauncher.json exit_codes)."""
    d = next((x[6:] for x in argv if x.startswith("--dir=")), "")
    exe = os.path.join(os.path.abspath(d), "Rugrats.exe") if d else ""
    if not exe or not os.path.isfile(exe):
        print("The game has not been built yet (no Rugrats.exe in the --dir folder).", flush=True)
        return 2
    rest = [x for x in argv if x != "--play" and not x.startswith("--dir=")]
    return subprocess.call([exe] + rest, cwd=os.path.dirname(exe))


def installed_dir():
    d = cfg_load().get("install_dir", "")
    return d if d and os.path.isfile(os.path.join(d, "Rugrats.exe")) else ""


# ---- the TempleOS version (recomp/templeos/README.md) ------------------------------------------------------------
TOS_KEY = "built.txt"   # build_key() of the finished rugrats.iso


def tos_folder(d):
    return os.path.join(d, "templeos")


def tos_built(d):
    try:
        with open(os.path.join(tos_folder(d), TOS_KEY), encoding="ascii") as f:
            return f.read().strip() == build_key() and os.path.isfile(os.path.join(tos_folder(d), "rugrats.iso"))
    except OSError:
        return False


def tos_running(d):
    vmx, exe = os.path.join(tos_folder(d), "TempleOS.vmx"), tos_play.find_vmrun()
    return bool(exe) and os.path.exists(vmx) and tos_play.running(exe, vmx)


def tos_play_game(d, cc="", log=print, gui=True):
    """Build the TempleOS version from the installed game's disc if it isn't there (or is out of date), then start it."""
    t = tos_folder(d)
    try:
        if not tos_play.find_vmrun():
            raise InstallError("VMware Workstation Pro is needed to run TempleOS, and it is not installed.\n\nIt is free; get it from\n"
                               + tos_play.VMWARE_URL)
        if tos_running(d):
            raise InstallError("TempleOS is already running: use its VMware window, or shut it down there first.")
        if not tos_built(d):
            disc = ini_str(os.path.join(d, "rugrats.ini"), "game", "disc")
            if not os.path.isfile(disc):
                raise InstallError("The disc image is missing (moved or deleted?). Press Play once to pick it again.")
            ccp = find_cc(cc)
            if not ccp:
                raise InstallError("No C compiler (clang) found.")
            os.makedirs(t, exist_ok=True)
            if shutil.disk_usage(t).free < 2 << 30:
                raise InstallError("The TempleOS version needs about 2 GB of free disk space in\n" + t)
            log("Checking the disc image (SHA1)...")
            verify_disc(disc)
            log("Building the TempleOS version from your disc...")
            key = os.path.join(t, TOS_KEY)
            if os.path.exists(key):
                os.remove(key)
            p = subprocess.Popen([console_python(), "-I", os.path.join(HERE, "templeos", "tos_build.py"), disc, t, "--cc", ccp],
                                 stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors="replace",
                                 creationflags=NO_WINDOW if os.name == "nt" else 0)
            for line in p.stdout:
                if line.strip():
                    log("  " + line.rstrip())
            if p.wait():
                raise InstallError("Building the TempleOS version failed. See the log above.")
            with open(key, "w", encoding="ascii") as f:
                f.write(build_key() + "\n")
        tos_play.start(t, log, gui)
    except tos_play.TosError as e:
        raise InstallError(str(e))


def tos_uninstall(d, purge, log):
    """The memory card (saves*.vmdk) stays unless purge. Only names we or VMware make are deleted."""
    t = tos_folder(d)
    if not os.path.isdir(t):
        return
    if not TOS_EDITION:   # made by the TempleOS Edition's launcher, which knows what is in there
        log(f"Left alone: {t} (the TempleOS Edition's own launcher removes it)")
        return
    if tos_running(d):
        raise InstallError("TempleOS is still running: shut its virtual machine down first.")
    ours = re.compile(r"rugrats\.iso(\.part)?|TempleOS(-\d+)?\.(ISO|ISO\.part|vmx|vmx\.part|vmxf|vmsd|nvram|scoreboard)|nvram|built\.txt|vmware(-\d+)?\.log"
                      r"|[0-9a-f\-]{36}\.vmem" + (r"|saves(-flat)?\.vmdk" if purge else ""), re.I)
    for n in os.listdir(t):
        p = os.path.join(t, n)
        try:
            if os.path.isfile(p) and ours.fullmatch(n):
                os.remove(p)
            elif os.path.isdir(p) and (n == "_build" or n.endswith(".lck")):
                shutil.rmtree(p, ignore_errors=True)
        except OSError as e:
            raise InstallError(f"Can't delete {p}: {e}")
    try:
        os.rmdir(t)
    except OSError:
        pass
    log(f"Deleted the TempleOS version" + ("" if purge or not os.path.isdir(t) else f"; its memory card is kept in {t}"))


# ---- desktop shortcut + uninstall -------------------------------------------------------------------------------
LNK_NAME = "Rugrats - Search for Reptar.lnk"


def shortcut_path():
    d = os.environ.get("RUGRATS_LAUNCHER_DESKTOP")  # testing: write the shortcut somewhere else
    if not d:
        buf = ctypes.create_unicode_buffer(520)
        ctypes.windll.shell32.SHGetFolderPathW(None, 0x10, None, 0, buf)  # CSIDL_DESKTOPDIRECTORY
        d = buf.value or os.path.join(os.path.expanduser("~"), "Desktop")
    return os.path.normpath(os.path.join(d, LNK_NAME))


def remember_shortcut(lnk):
    """Shortcuts made somewhere other than the desktop are listed in launcher.json so uninstall can remove them."""
    c = cfg_load()
    lst = [p for p in c.get("shortcuts", []) if os.path.normcase(p) != os.path.normcase(lnk)]
    c["shortcuts"] = lst + [lnk]
    cfg_save(c)


def make_shortcut(d, lnk=None):
    """Shortcut that starts the installed game (desktop when lnk is None). Returns the .lnk path."""
    lnk = os.path.abspath(lnk) if lnk else shortcut_path()
    if not lnk.lower().endswith(".lnk"):
        lnk += ".lnk"
    ps = ("$s=(New-Object -ComObject WScript.Shell).CreateShortcut($env:RR_LNK);$s.TargetPath=$env:RR_EXE;"
          "$s.WorkingDirectory=$env:RR_DIR;$s.Description='Rugrats: Search for Reptar (native PC port)';$s.Save()")
    env = dict(os.environ, RR_LNK=lnk, RR_EXE=os.path.join(d, "Rugrats.exe"), RR_DIR=d)
    try:
        r = subprocess.run(["powershell", "-NoProfile", "-NonInteractive", "-Command", ps], env=env,
                           capture_output=True, text=True, errors="replace",
                           creationflags=NO_WINDOW if os.name == "nt" else 0)
    except OSError as e:
        raise InstallError(f"Can't make the shortcut: {e}")
    if r.returncode or not os.path.isfile(lnk):
        raise InstallError("Can't make the shortcut.\n" + (r.stderr or r.stdout).strip()[:400])
    remember_shortcut(lnk)
    return lnk


# ---- Steam: the game as a "non-Steam game" (userdata/<id>/config/shortcuts.vdf, binary KeyValues) ----------------
STEAM_NAME = APP
VDF_MAP, VDF_STR, VDF_INT, VDF_END = 0, 1, 2, 8
VDF_RAW = {3: 4, 7: 8, 10: 8}  # float32, uint64, int64: kept as bytes


def _vdf_cstr(b, i):
    j = b.index(b"\0", i)
    return b[i:j].decode("utf-8", "surrogateescape"), j + 1


def vdf_parse(b, i=0):
    """Binary KeyValues map -> list of [type, key, value]; nested maps are lists. Returns (list, next index)."""
    out = []
    while True:
        if i >= len(b):
            raise InstallError("shortcuts.vdf is cut short")
        t = b[i]
        i += 1
        if t == VDF_END:
            return out, i
        k, i = _vdf_cstr(b, i)
        if t == VDF_MAP:
            v, i = vdf_parse(b, i)
        elif t == VDF_STR:
            v, i = _vdf_cstr(b, i)
        elif t == VDF_INT:
            v, i = int.from_bytes(b[i:i + 4], "little", signed=True), i + 4
        elif t in VDF_RAW:
            v, i = b[i:i + VDF_RAW[t]], i + VDF_RAW[t]
        else:
            raise InstallError(f"shortcuts.vdf has an unknown field type {t}")
        out.append([t, k, v])


def vdf_dump(m):
    o = bytearray()
    for t, k, v in m:
        o += bytes([t]) + k.encode("utf-8", "surrogateescape") + b"\0"
        if t == VDF_MAP:
            o += vdf_dump(v)
        elif t == VDF_STR:
            o += v.encode("utf-8", "surrogateescape") + b"\0"
        elif t == VDF_INT:
            o += (v & 0xFFFFFFFF).to_bytes(4, "little")
        else:
            o += v
    return bytes(o + bytes([VDF_END]))


def _vdf_get(m, key, default=None):
    for t, k, v in m:
        if k.lower() == key.lower():
            return v
    return default


def steam_dir():
    try:
        import winreg
        with winreg.OpenKey(winreg.HKEY_CURRENT_USER, r"Software\Valve\Steam") as k:
            p = winreg.QueryValueEx(k, "SteamPath")[0]
    except OSError:
        return ""
    p = os.path.normpath(p)
    return p if os.path.isfile(os.path.join(p, "steam.exe")) else ""


def steam_config_dir():
    """userdata/<account>/config of the Steam user who is (or was last) logged in."""
    p = os.environ.get("RUGRATS_LAUNCHER_STEAM")  # testing: a config folder of our own
    if p:
        return p
    root = steam_dir()
    if not root:
        raise InstallError("Steam isn't installed (or has never been started) on this PC.")
    ud = os.path.join(root, "userdata")
    try:
        import winreg
        with winreg.OpenKey(winreg.HKEY_CURRENT_USER, r"Software\Valve\Steam\ActiveProcess") as k:
            uid = winreg.QueryValueEx(k, "ActiveUser")[0]
        if uid and os.path.isdir(os.path.join(ud, str(uid))):
            return os.path.join(ud, str(uid), "config")
    except OSError:
        pass
    users = [os.path.join(ud, n) for n in (os.listdir(ud) if os.path.isdir(ud) else []) if n.isdigit() and n != "0"]
    if not users:
        raise InstallError("No Steam account found. Start Steam and log in once, then try again.")
    users.sort(key=lambda u: os.path.getmtime(os.path.join(u, "config", "localconfig.vdf"))
               if os.path.isfile(os.path.join(u, "config", "localconfig.vdf")) else 0, reverse=True)
    return os.path.join(users[0], "config")


def steam_running():
    if os.environ.get("RUGRATS_LAUNCHER_STEAM"):
        return False
    try:
        r = subprocess.run(["tasklist", "/FI", "IMAGENAME eq steam.exe", "/NH"], capture_output=True, text=True,
                           errors="replace", creationflags=NO_WINDOW)
    except OSError:
        return False
    return "steam.exe" in r.stdout.lower()


def steam_appid(exe_quoted, name):
    """Steam's id for a non-Steam shortcut (crc32 of exe + name, top bit set), as the signed int it stores."""
    import zlib
    v = zlib.crc32((exe_quoted + name).encode("utf-8")) | 0x80000000
    return v - (1 << 32)


def add_to_steam(d):
    """Add (or update) the installed game in Steam's library as a non-Steam game. Steam must not be running (it
    keeps its own copy and writes it back on exit). Returns (shortcuts.vdf path, "added" | "updated")."""
    cdir = steam_config_dir()
    vdf = os.path.join(cdir, "shortcuts.vdf")
    exe = os.path.join(os.path.abspath(d), "Rugrats.exe")
    exe_q = f'"{exe}"'
    start = f'"{os.path.abspath(d)}"'
    if os.path.isfile(vdf):
        with open(vdf, "rb") as f:
            raw = f.read()
        top, end = vdf_parse(raw)
        if end != len(raw):
            raise InstallError("shortcuts.vdf has extra bytes at the end; not touching it.")
    else:
        raw, top = None, []
    sc = _vdf_get(top, "shortcuts")
    if sc is None:
        sc = []
        top.append([VDF_MAP, "shortcuts", sc])
    hit = None
    for t, k, e in sc:
        if t == VDF_MAP and (os.path.normcase(_vdf_get(e, "Exe", "").strip('"')) == os.path.normcase(exe)
                             or _vdf_get(e, "AppName", "") == STEAM_NAME):
            hit = e
            break
    fields = [(VDF_INT, "appid", steam_appid(exe_q, STEAM_NAME)), (VDF_STR, "AppName", STEAM_NAME),
              (VDF_STR, "Exe", exe_q), (VDF_STR, "StartDir", start), (VDF_STR, "icon", exe),
              (VDF_STR, "ShortcutPath", ""), (VDF_STR, "LaunchOptions", ""), (VDF_INT, "IsHidden", 0),
              (VDF_INT, "AllowDesktopConfig", 1), (VDF_INT, "AllowOverlay", 1), (VDF_INT, "openvr", 0),
              (VDF_INT, "Devkit", 0), (VDF_STR, "DevkitGameID", ""), (VDF_INT, "DevkitOverrideAppID", 0),
              (VDF_INT, "LastPlayTime", 0), (VDF_STR, "FlatpakAppID", ""), (VDF_STR, "sortas", ""),
              (VDF_MAP, "tags", [])]
    if hit is None:
        nums = [int(k) for t, k, e in sc if k.isdigit()]
        sc.append([VDF_MAP, str(max(nums) + 1 if nums else 0), [list(f) for f in fields]])
        how = "added"
    else:  # same game moved / reinstalled: fix its paths, keep the user's own choices (hidden, tags, options)
        for t, k, v in fields:
            if k in ("appid", "AppName", "Exe", "StartDir", "icon"):
                for f in hit:
                    if f[1].lower() == k.lower():
                        f[0], f[2] = t, v
                        break
                else:
                    hit.append([t, k, v])
        how = "updated"
    out = vdf_dump(top)
    os.makedirs(cdir, exist_ok=True)
    try:
        if raw is not None:
            with open(vdf + ".rugrats-backup", "wb") as f:  # Steam's list as it was before our last change
                f.write(raw)
        with open(vdf + ".tmp", "wb") as f:
            f.write(out)
        os.replace(vdf + ".tmp", vdf)
    except OSError as e:
        raise InstallError(f"Can't write {vdf}: {e}")
    return vdf, how


def uninstall(d, purge=False, log=print):
    """Remove what install() and the game put in d. purge=False keeps rugrats.ini and saves/ (a reinstall into the
    same folder picks them up). Only known names are deleted; anything else in the folder is left alone."""
    d = os.path.abspath(d)
    tos_uninstall(d, purge, log)
    files = ["Rugrats.exe", "rugrats.log", "rugrats.1.log", "rugrats.2.log", os.path.join("disc", "rugrats.bin")] + (["rugrats.ini", RA_FILE] if purge else [])
    trees = ["_build", HD_TOOLS] + (["saves"] if purge else [])   # hdtools: the AI pack's PyTorch download
    for name in files:
        p = os.path.join(d, name)
        if os.path.isfile(p):
            try:
                os.remove(p)
            except OSError as e:
                raise InstallError(f"Can't delete {p} (is the game still running?): {e}")
            log(f"Deleted {p}")
    for name in trees:
        p = os.path.join(d, name)
        if os.path.isdir(p):
            shutil.rmtree(p, ignore_errors=True)
            log(f"Deleted {p}")
    for p in (os.path.join(d, "disc"), d):  # only goes when empty
        try:
            os.rmdir(p)
        except OSError:
            pass
    c = cfg_load()
    for lnk in [shortcut_path()] + c.get("shortcuts", []):
        if lnk.lower().endswith(".lnk") and os.path.isfile(lnk):
            try:
                os.remove(lnk)
                log(f"Deleted {lnk}")
            except OSError:
                pass
    if c.pop("shortcuts", None) is not None:
        cfg_save(c)
    if purge:
        c = cfg_load()
        if os.path.normcase(c.get("install_dir", "")) == os.path.normcase(d):
            c.pop("install_dir")
            cfg_save(c)
    log("Uninstalled." if purge or not os.path.isdir(d) else f"Uninstalled. Settings and saves are kept in {d}")


# ---- mods (spec: recomp/MODDING.md; the game's loader is runtime/mods.c and accepts exactly the same files) -------
MOD_API = 4
MOD_TEXTS = (*range(232), *range(236, 272))   # texts a mod can replace, and the longest (TEXT_* in mods.c)
MOD_TEXT_LEN = 159
TEX_NAME = re.compile(r"[0-9a-fA-F]{16}(-[0-9a-fA-F]{16})?\.png", re.I)
MOD_INI_MAX = 256 * 1024
MOD_FILES_MAX = 100000   # texture packs can hold many pictures
MOD_BYTES_MAX = 4 * 1024 * 1024 * 1024
MOD_ID = re.compile(r"[A-Za-z0-9_.\-]{1,63}")
GS_TYPES = {0x80: (2, "w"), 0x30: (1, "w"), 0x10: (2, "a"), 0x11: (2, "a"), 0x20: (1, "a"), 0x21: (1, "a"),
            0xD0: (2, "c"), 0xD1: (2, "c"), 0xD2: (2, "c"), 0xD3: (2, "c"),
            0xE0: (1, "c"), 0xE1: (1, "c"), 0xE2: (1, "c"), 0xE3: (1, "c")}
# Phase 1 mods are text only. Code arrives with later phases and will be asked about explicitly.
MOD_REFUSE_EXT = {".exe", ".dll", ".bat", ".cmd", ".ps1", ".vbs", ".js", ".jse", ".wsf", ".scr", ".com", ".msi",
                  ".lnk", ".reg", ".hta", ".cpl", ".sys"}


class ModError(Exception):
    pass


def _ram_off(a, align):
    """Guest address -> offset in the 2 MB of main RAM, or None (same rule as ram_off in mods.c)."""
    if (a >> 24) not in (0x00, 0x80, 0xA0):
        return None
    a &= 0xFFFFFF
    return a if a < 0x200000 and a % align == 0 else None


def _num(s):
    return int(s, 0) if not s.startswith("-") else int(s, 0) & 0xFFFFFFFF


def parse_mod(folder):
    """Read mods/<id>/mod.ini. Returns a dict; 'error' is set when the game would refuse the mod."""
    mid = os.path.basename(os.path.normpath(folder))
    m = {"id": mid, "name": "", "version": "", "author": "", "description": "", "api": 0, "ram": 0, "gs": 0,
         "writes": [], "files": [], "texts": {}, "textures": [], "texdir": "", "tex_bad": 0, "error": "", "path": folder}
    try:
        if not MOD_ID.fullmatch(mid):
            raise ModError("folder name may use only letters, digits, _ - .")
        p = os.path.join(folder, "mod.ini")
        if not os.path.isfile(p):
            raise ModError("no mod.ini")
        if os.path.getsize(p) > MOD_INI_MAX:
            raise ModError("mod.ini is bigger than 256 KB")
        with open(p, "rb") as f:
            raw = f.read()
        lines = raw.decode("utf-8-sig", errors="replace").replace("\r", "").split("\n")
        sec = ""
        i = 0
        while i < len(lines):
            ln, s = i + 1, lines[i].strip()
            i += 1
            if not s or s[0] in ";#":
                continue
            if s.startswith("["):
                if "]" not in s:
                    raise ModError(f"line {ln}: bad section")
                sec = s[1:s.index("]")].strip().lower()
                if sec not in ("mod", "ram", "gameshark", "files", "patch", "textures", "text", "glyphs"):
                    raise ModError(f"section [{sec}] needs a newer build")
                continue
            if sec == "mod":
                if "=" in s:
                    k, v = (x.strip() for x in s.split("=", 1))
                    k = k.lower()
                    if k == "api":
                        m["api"] = int(v) if v.isdigit() else 0
                    elif k in ("name", "version", "author", "description"):
                        m[k] = v
                continue
            if sec == "text":
                k, eq, v = (x.strip() for x in s.partition("="))
                if not eq or not k.isdigit() or int(k) not in MOD_TEXTS:
                    raise ModError(f"line {ln}: want <number 0 to 231 or 236 to 271> = <text>")
                if len(v) >= 2 and v[0] == v[-1] == '"':
                    v = v[1:-1]
                v = re.sub(r"\\([n\\])", lambda g: "\n" if g.group(1) == "n" else "\\", v)
                if not v or len(v) > MOD_TEXT_LEN:
                    raise ModError(f"line {ln}: a text has 1 to {MOD_TEXT_LEN} characters")
                if any(ord(c) > 0xFF or (ord(c) < 32 and c != "\n") for c in v):
                    raise ModError(f"line {ln}: a character the game's fonts can't show")
                if int(k) in m["texts"]:
                    raise ModError(f"line {ln}: text {int(k)} is given twice")
                m["texts"][int(k)] = v
                continue
            s = s.split(";", 1)[0].strip()
            if not s:
                continue
            if sec == "glyphs":
                g = re.fullmatch(r"([0-2])\s+([2-9a-f][0-9a-f])\s*=\s*(\d+)\s+(\d+)\s+(\d+)\s+(\d+)", s, re.I)
                if not g or any(int(n) > top for n, top in zip(g.groups()[2:], (255, 255, 64, 32))):
                    raise ModError(f"line {ln}: want <font 0 to 2> <character 20 to ff> = <u> <v> <width> <drop>")
                continue
            if sec == "ram":
                f = s.split()
                if len(f) != 4:
                    raise ModError(f"line {ln}: want <when> <address> <type> <value>")
                when, a, ty, v = f
                if when.lower() != "always" and not (when.lower().startswith("level:") and when[6:].isdigit()
                                                     and int(when[6:]) <= 63):
                    raise ModError(f"line {ln}: <when> must be always or level:<n>")
                size = {"u8": 1, "s8": 1, "u16": 2, "s16": 2, "u32": 4, "s32": 4}.get(ty.lower())
                if not size:
                    raise ModError(f"line {ln}: type must be u8, u16 or u32")
                try:
                    off = _ram_off(int(a, 16), size)
                except ValueError:
                    off = None
                if off is None:
                    raise ModError(f"line {ln}: address {a} is not in main RAM (or not aligned)")
                try:
                    _num(v)
                except ValueError:
                    raise ModError(f"line {ln}: bad value {v}")
                m["ram"] += 1
                m["writes"].append((off, size))
            elif sec == "gameshark":
                g = re.fullmatch(r"([0-9A-Fa-f]{8}) ([0-9A-Fa-f]{4})", s)
                if not g:
                    raise ModError(f"line {ln}: GameShark codes look like 800E2CEC 00FF")
                a, v = int(g.group(1), 16), int(g.group(2), 16)
                t = a >> 24
                m["gs"] += 1
                if t == 0x50:
                    n, step = (a >> 8) & 0xFF, a & 0xFF
                    g2 = re.fullmatch(r"([0-9A-Fa-f]{8}) ([0-9A-Fa-f]{4})",
                                      lines[i].split(";", 1)[0].strip()) if i < len(lines) else None
                    if not g2:
                        raise ModError(f"line {ln}: serial code needs a second line")
                    b = int(g2.group(1), 16)
                    if b >> 24 not in (0x80, 0x30):
                        raise ModError(f"line {ln}: serial code must be followed by an 80 or 30 code")
                    size = 2 if b >> 24 == 0x80 else 1
                    i += 1
                    for k in range(n):
                        off = _ram_off((b & 0xFFFFFF) + k * step, size)
                        if off is None:
                            raise ModError(f"line {ln + 1}: serial code runs outside main RAM")
                        m["writes"].append((off, size))
                    continue
                if t not in GS_TYPES:
                    raise ModError(f"line {ln}: GameShark code type {t:02X} is not supported")
                size, kind = GS_TYPES[t]
                off = _ram_off(a & 0xFFFFFF, size)
                if off is None:
                    raise ModError(f"line {ln}: address {a & 0xFFFFFF:06X} is not in main RAM (or not aligned)")
                if kind != "c":
                    m["writes"].append((off, size))
            elif sec == "textures":
                k, _, v = (x.strip() for x in s.partition("="))
                parts = re.split(r"[\\/]", v) if v else []
                if k.lower() != "folder" or not v or ":" in v or v[0] in "/\\" or ".." in parts or "" in parts:
                    raise ModError(f"line {ln}: want folder = <folder inside the mod>")
                td = os.path.join(folder, *parts)
                if not os.path.isdir(td):
                    raise ModError(f"line {ln}: texture folder {v} not found")
                m["texdir"] = v
                for f in os.listdir(td):
                    if f.lower().endswith(".png"):
                        if TEX_NAME.fullmatch(f):
                            m["textures"].append(f.lower())
                        else:
                            m["tex_bad"] += 1
            elif sec in ("files", "patch"):
                if "=" not in s:
                    raise ModError(f"line {ln}: want <disc path> = <file in the mod>")
                disc, src = (x.strip() for x in s.split("=", 1))
                disc = disc.replace("\\", "/").strip("/").split(";")[0].upper()
                if not disc or not src:
                    raise ModError(f"line {ln}: want <disc path> = <file in the mod>")
                parts = re.split(r"[\\/]", src)
                if ":" in src or src[0] in "/\\" or ".." in parts or "" in parts:
                    raise ModError(f"line {ln}: {src} must be a plain path inside the mod folder")
                if any(f[0] == disc for f in m["files"]):
                    raise ModError(f"line {ln}: {disc} is replaced twice in this mod")
                if len(m["files"]) >= 256:
                    raise ModError("more than 256 files")
                if not os.path.isfile(os.path.join(folder, *parts)):
                    raise ModError(f"line {ln}: {src}: file not found")
                m["files"].append((disc, sec == "patch", os.path.join(folder, *parts), ln))
            else:
                raise ModError(f"line {ln}: outside a section")
        if m["api"] > MOD_API:
            raise ModError(f"needs mod API {m['api']} (this launcher has {MOD_API})")
    except ModError as e:
        m["error"] = str(e)
    except OSError as e:
        m["error"] = f"can't read: {e}"
    return m


def check_mod_files(m, disc):
    """The checks the game makes when it starts (mods.c make_repl), against the user's disc. disc = psxdisc.Disc."""
    import zlib
    if m["error"] or not m["files"] or disc is None:
        return
    try:
        for name, patch, src, ln in m["files"]:
            f = disc.files.get("/" + name)
            if not f:
                raise ModError(f"line {ln}: no file {name} on the disc")
            lba, size, _ = f
            stream = any(disc.raw(lba + k)[15] == 2 and disc.raw(lba + k)[18] & 0x60
                         for k in range(min(8, (size + 2047) // 2048)))
            n = os.path.getsize(src)
            if stream and patch:
                raise ModError(f"line {ln}: {name} is a streamed file (movie/audio): use [files] with raw sectors")
            if stream and not (n and (n % 2352 == 0 or n % 2336 == 0) and n <= 512 << 20):
                raise ModError(f"line {ln}: {name} is a streamed file: give raw sectors (2352 or 2336 bytes each, as "
                               "modkit extract writes them), up to 512 MB")
            if not stream and n > 64 << 20:
                raise ModError(f"line {ln}: {os.path.basename(src)}: file too big")
            if patch:
                with open(src, "rb") as fp:
                    p = fp.read()
                if p[:4] != b"BPS1" or len(p) < 19:
                    raise ModError(f"line {ln}: {os.path.basename(src)}: not a BPS patch")
                orig = disc.read_extent(lba, size)
                if zlib.crc32(orig) != int.from_bytes(p[-12:-8], "little"):
                    raise ModError(f"line {ln}: {os.path.basename(src)}: the patch is for a different version of "
                                   "this file")
    except ModError as e:
        m["error"] = str(e)
        m["on"] = False
    except OSError as e:
        m["error"] = f"can't read: {e}"
        m["on"] = False


def open_disc(d):
    """The installed game's disc image as psxdisc.Disc, or None."""
    try:
        from psxdisc import Disc
        p = ini_str(os.path.join(d, "rugrats.ini"), "game", "disc") if d else ""
        return Disc(p) if p and os.path.isfile(p) else None
    except (OSError, ValueError):
        return None


def mod_summary(m):
    if m["error"]:
        return "Not loaded: " + m["error"]
    kinds = []
    if m["textures"] or m["texdir"]:
        kinds.append(f"{len(m['textures'])} texture" + ("s" if len(m["textures"]) != 1 else ""))
    if m["files"]:
        kinds.append(f"{len(m['files'])} file" + ("s" if len(m["files"]) != 1 else ""))
    if m["texts"]:
        kinds.append(f"{len(m['texts'])} text" + ("s" if len(m["texts"]) != 1 else ""))
    if m["ram"]:
        kinds.append(f"{m['ram']} RAM write" + ("s" if m["ram"] != 1 else ""))
    if m["gs"]:
        kinds.append(f"{m['gs']} GameShark code" + ("s" if m["gs"] != 1 else ""))
    out = ", ".join(kinds) or "empty"
    if m.get("tex_bad"):
        out += f" ({m['tex_bad']} .png with a wrong name ignored)"
    return out


def mods_folder(d):
    return os.path.join(d, "mods")


def mods_enabled(ini):
    return [x for x in re.split(r"[,\s]+", ini_str(ini, "mods", "enabled")) if x] if ini else []


def mods_set_enabled(ini, ids):
    ini_set(ini, "mods", "enabled", ",".join(ids))


def list_mods(d):
    """Installed mods in the game's order: enabled ones in load order, then the rest by name. Each gets 'on'."""
    md = mods_folder(d)
    found = {}
    if os.path.isdir(md):
        for n in os.listdir(md):
            if os.path.isdir(os.path.join(md, n)) and not n.startswith("."):
                found[n.lower()] = parse_mod(os.path.join(md, n))
    out = []
    for mid in mods_enabled(os.path.join(d, "rugrats.ini")):
        m = found.pop(mid.lower(), None)
        if m:
            m["on"] = not m["error"]
            out.append(m)
    for k in sorted(found):
        found[k]["on"] = False
        out.append(found[k])
    if any(m["files"] and not m["error"] for m in out):
        disc = open_disc(d)
        for m in out:
            check_mod_files(m, disc)
    return out


def mod_conflicts(mods):
    """Warnings for enabled mods writing the same RAM bytes or replacing the same disc file (later one wins)."""
    owner, files, out, tex_hit = {}, {}, [], {}
    for m in mods:
        if not m["on"]:
            continue
        for name in m["textures"]:
            if name in files and files[name] != m["id"]:
                tex_hit.setdefault(files[name], 0)
                tex_hit[files[name]] += 1
            files[name] = m["id"]
        for other, n in tex_hit.items():
            out.append(f"'{m['id']}' and '{other}' both replace {n} texture{'s' if n != 1 else ''}; '{m['id']}' wins "
                       "(later in the list).")
        tex_hit.clear()
        for disc, *_ in m["files"]:
            if disc in files and files[disc] != m["id"]:
                out.append(f"'{m['id']}' and '{files[disc]}' both replace {disc}; '{m['id']}' wins (later in the list).")
            files[disc] = m["id"]
        hit = set()
        for off, size in m["writes"]:
            for b in range(off, off + size):
                if b in owner and owner[b] != m["id"]:
                    hit.add(owner[b])
                owner[b] = m["id"]
        for h in sorted(hit):
            out.append(f"'{m['id']}' and '{h}' write the same memory; '{m['id']}' wins (later in the list).")
    return out


def _check_names(names):
    if len(names) > MOD_FILES_MAX:
        raise ModError(f"more than {MOD_FILES_MAX} files")
    for n in names:
        p = n.replace("\\", "/")
        parts = [x for x in p.split("/") if x]
        if p.startswith("/") or re.match(r"^[A-Za-z]:", p) or ".." in parts:
            raise ModError(f"unsafe path inside the mod: {n}")
        if os.path.splitext(p)[1].lower() in MOD_REFUSE_EXT:
            raise ModError(f"contains a program or script ({n}); mods of this version are data only")


def add_mod(src, d, replace=False):
    """Install a mod from a .zip or a folder into <d>/mods/<id>. Returns the parsed mod. The zip may hold mod.ini at
    its root (id = zip name) or inside one top folder (id = that folder)."""
    import zipfile
    md = mods_folder(d)
    os.makedirs(md, exist_ok=True)
    tmp = os.path.join(md, ".adding")
    shutil.rmtree(tmp, ignore_errors=True)
    try:
        if os.path.isdir(src):
            names = [os.path.relpath(os.path.join(r, f), src) for r, _, fs in os.walk(src) for f in fs]
            _check_names(names)
            if sum(os.path.getsize(os.path.join(src, n)) for n in names) > MOD_BYTES_MAX:
                raise ModError("mod is bigger than 4 GB")
            if not os.path.isfile(os.path.join(src, "mod.ini")):
                raise ModError("no mod.ini in that folder")
            mid, root = os.path.basename(os.path.normpath(src)), src
            shutil.copytree(src, tmp)
            root = tmp
        else:
            try:
                z = zipfile.ZipFile(src)
            except (zipfile.BadZipFile, OSError) as e:
                raise ModError(f"not a zip file: {e}")
            with z:
                infos = [i for i in z.infolist() if not i.is_dir()]
                _check_names([i.filename for i in infos])
                if sum(i.file_size for i in infos) > MOD_BYTES_MAX:
                    raise ModError("mod is bigger than 4 GB")
                names = [i.filename.replace("\\", "/") for i in infos]
                if "mod.ini" in names:
                    mid, prefix = os.path.splitext(os.path.basename(src))[0], ""
                else:
                    tops = {n.split("/")[0] for n in names}
                    if len(tops) != 1 or tops.pop() + "/mod.ini" not in names:
                        raise ModError("no mod.ini at the top of the zip (or in one top folder)")
                    mid = names[0].split("/")[0]
                    prefix = mid + "/"
                for i, n in zip(infos, names):
                    out = os.path.join(tmp, *n[len(prefix):].split("/"))
                    os.makedirs(os.path.dirname(out), exist_ok=True)
                    with z.open(i) as fi, open(out, "wb") as fo:
                        shutil.copyfileobj(fi, fo)
            root = tmp
        if not MOD_ID.fullmatch(mid):
            mid = re.sub(r"[^A-Za-z0-9_.\-]", "_", mid)[:63].strip(".") or "mod"
        target = os.path.join(md, mid)
        if os.path.exists(target):
            if not replace:
                raise ModError(f"a mod named '{mid}' is already installed")
            shutil.rmtree(target)
        os.replace(root, target)
        return parse_mod(target)
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


def remove_mod(d, mid):
    md = os.path.abspath(mods_folder(d))
    target = os.path.abspath(os.path.join(md, mid))
    if not MOD_ID.fullmatch(mid) or os.path.dirname(target) != md or not os.path.isdir(target):
        raise ModError(f"no installed mod '{mid}'")
    shutil.rmtree(target)
    ini = os.path.join(d, "rugrats.ini")
    on = mods_enabled(ini)
    if any(x.lower() == mid.lower() for x in on):
        mods_set_enabled(ini, [x for x in on if x.lower() != mid.lower()])


def copy_example_mods(dest, log=print):
    """recomp/mods/* (our own example mods) into the install's mods folder, off, without touching existing ones."""
    src = os.path.join(HERE, "mods")
    if not os.path.isdir(src):
        return
    for n in sorted(os.listdir(src)):
        t = os.path.join(mods_folder(dest), n)
        if os.path.isfile(os.path.join(src, n, "mod.ini")) and not os.path.exists(t):
            shutil.copytree(os.path.join(src, n), t)
            log(f"Example mod added (off): {n}")


# ---- HD textures (Mods tab): a texture pack made from the player's own disc ------------------------------------------
# Quick: tools/quickpack.py + tools/upscale.c (xBR-style, built with the game's clang; no downloads, seconds).
# AI: tools/hdpack.py with a 4x model file the player picks (none is fetched or shipped: its licence is theirs). Its
# PyTorch, spandrel, NumPy and Pillow are downloaded once into <game>/hdtools/site with pip run from its own wheel
# (the launcher's Python has no pip), never into a system Python. Both write a mod and switch it on, the other off.
HD_QUICK, HD_AI = "hd_quick", "hd_ai"
HD_TOOLS = "hdtools"
HD_READY = "ready.txt"
CUDA_INDEXES = ("cu134", "cu132", "cu130", "cu129", "cu128", "cu126")   # newest first; cu13x = CUDA 13.x
TORCH_INDEX = "https://download.pytorch.org/whl/"
PYPI = "https://pypi.org/pypi/{}/json"
HD_HELPERS = ["spandrel", "safetensors", "einops", "numpy", "pillow", "typing_extensions"]   # spandrel's needs
PROGRESS = re.compile(r"^\s*(\d+)/(\d+)\s*$")


class HdStop(Exception):
    pass


def hd_folder(d, mid):
    return os.path.join(mods_folder(d), mid)


def hd_switch_on(d, mid):
    """The pack on, last in the load order (wins over other texture mods); the other HD pack off."""
    ini = os.path.join(d, "rugrats.ini")
    other = HD_AI if mid == HD_QUICK else HD_QUICK
    on = [x for x in mods_enabled(ini) if x.lower() not in (mid, other)]
    mods_set_enabled(ini, on + [mid])


def hd_count(d, mid):
    t = os.path.join(hd_folder(d, mid), "textures")
    return sum(1 for n in os.listdir(t) if TEX_NAME.fullmatch(n)) if os.path.isdir(t) else 0


def _hd_tidy(d, mid):   # a stopped run leaves at most one half-written picture per job: never shown to the game
    t = os.path.join(hd_folder(d, mid), "textures")
    if os.path.isdir(t):
        for n in os.listdir(t):
            if n.endswith(".part"):
                try:
                    os.remove(os.path.join(t, n))
                except OSError:
                    pass


def _hd_run(cmd, log, progress, proc, cwd=None):
    """Runs a tool, shows its lines, turns "n/total" lines into progress. proc["p"] lets the window stop it."""
    if proc.get("stop"):
        raise HdStop()
    p = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors="replace", cwd=cwd,
                         creationflags=NO_WINDOW if os.name == "nt" else 0)
    proc["p"] = p
    tail = []
    for line in p.stdout:
        s = line.rstrip()
        m = PROGRESS.match(s)
        if m and progress:
            progress(int(m[1]) / max(1, int(m[2])))
        elif s:
            log("  " + s)
            tail = (tail + [s])[-12:]
    rc = p.wait()
    proc["p"] = None
    if proc.get("stop"):
        raise HdStop()
    if rc:
        raise InstallError("It stopped with an error:\n" + "\n".join(tail[-6:]))


def _hd_disc(d):
    disc = ini_str(os.path.join(d, "rugrats.ini"), "game", "disc")
    if not os.path.isfile(disc):
        raise InstallError("The game's disc image is missing (moved or deleted?). Start the game once from Play to point at it.")
    return disc


def _hd_extra(d):
    dump = os.path.join(d, "textures_dump")   # the game's own dump (menus, letters, faces), if the player made one
    return ["--extra", dump] if os.path.isdir(dump) and os.listdir(dump) else []


def hd_make_quick(d, cc="", log=print, progress=None, proc=None):
    proc = {} if proc is None else proc
    ccp = find_cc(cc)
    if not ccp:
        raise InstallError("No C compiler (clang) found: the quick pack is built with the same one as the game.")
    out = hd_folder(d, HD_QUICK)
    log("Making HD textures (quick, no AI) from your disc...")
    try:
        _hd_run([console_python(), "-I", os.path.join(HERE, "tools", "quickpack.py"), out, "--disc", _hd_disc(d),
                 "--cc", ccp] + _hd_extra(d), log, progress, proc)
    finally:
        _hd_tidy(d, HD_QUICK)
    hd_switch_on(d, HD_QUICK)
    log(f"Done: {hd_count(d, HD_QUICK)} textures, switched on.")


def _get(url, timeout=60):
    req = urllib.request.Request(url, headers={"User-Agent": "RugratsRecomp-launcher"})
    with urllib.request.urlopen(req, timeout=timeout) as r:
        return r.read()


def _nvidia_cuda():
    """The newest CUDA the NVIDIA driver supports, as (major, minor); None without an NVIDIA card."""
    exe = shutil.which("nvidia-smi") or os.path.join(os.environ.get("SystemRoot", r"C:\Windows"), "System32", "nvidia-smi.exe")
    try:
        out = subprocess.run([exe], capture_output=True, text=True, timeout=20,
                             creationflags=NO_WINDOW if os.name == "nt" else 0).stdout
    except (OSError, subprocess.SubprocessError):
        return None
    m = re.search(r"CUDA(?: UMD)? Version:\s*(\d+)\.(\d+)", out)   # newer drivers: "CUDA UMD Version"
    return (int(m[1]), int(m[2])) if m else None


def hd_ai_plan():
    """What the AI setup would download: (index URL or None for PyPI's CPU build, what to tell the player)."""
    cuda = _nvidia_cuda()
    tag = f"cp{sys.version_info.major}{sys.version_info.minor}"
    if cuda:
        for ix in CUDA_INDEXES:
            want = (int(ix[2:-1]), int(ix[-1]))
            if want > cuda:
                continue
            try:
                page = _get(TORCH_INDEX + ix + "/torch/", 30).decode("utf-8", "replace")
            except (urllib.error.URLError, OSError):
                continue
            if re.search(rf"torch-[\d.]+\+{ix}-{tag}-{tag}-win_amd64\.whl", page):
                return TORCH_INDEX + ix, (f"PyTorch for your NVIDIA graphics card (CUDA {want[0]}.{want[1]}): "
                                          "about 3 GB to download, about 5 GB on disk")
    return None, ("PyTorch for the processor (no NVIDIA graphics card found): about 300 MB to download. "
                  "Without a graphics card making the pack is slow: count on an hour or more")


def hd_ai_ready(d):
    return os.path.isfile(os.path.join(d, HD_TOOLS, HD_READY))


def hd_ai_setup(d, index, log=print, progress=None, proc=None):
    proc = {} if proc is None else proc
    tools = os.path.join(d, HD_TOOLS)
    site = os.path.join(tools, "site")
    os.makedirs(tools, exist_ok=True)
    try:
        os.remove(os.path.join(tools, HD_READY))
    except OSError:
        pass
    log("Getting pip (the Python package installer)...")
    info = json.loads(_get(PYPI.format("pip")))
    whl = next(u for u in info["urls"] if u["filename"].endswith("-py3-none-any.whl"))
    pip = os.path.join(tools, whl["filename"])
    data = _get(whl["url"], 120)
    if hashlib.sha256(data).hexdigest() != whl["digests"]["sha256"]:
        raise InstallError("The pip download was damaged. Try again.")
    with open(pip, "wb") as f:
        f.write(data)
    base = [console_python(), "-I", os.path.join(pip, "pip"), "install", "--target", site, "--upgrade",
            "--no-warn-script-location", "--disable-pip-version-check", "--progress-bar", "off",
            "--no-cache-dir"]   # no second copy of the 3 GB in pip's own cache
    if progress:
        progress(0.05)
    log("Downloading PyTorch (this is the big one)...")
    _hd_run(base + ["torch", "torchvision"] + (["--index-url", index] if index else []), log, None, proc)
    if progress:
        progress(0.8)
    log("Downloading spandrel, NumPy and Pillow...")
    _hd_run(base + ["--no-deps"] + HD_HELPERS, log, None, proc)
    log("Checking that it works...")
    r = subprocess.run([console_python(), "-I", "-c", HD_RUNNER, site, "-", "-c",
                        "import torch, spandrel, numpy, PIL; print(torch.__version__, 'graphics card' if "
                        "torch.cuda.is_available() else 'processor')"],
                       capture_output=True, text=True, creationflags=NO_WINDOW if os.name == "nt" else 0)
    if r.returncode:
        raise InstallError("PyTorch was installed but does not start:\n" + (r.stdout + r.stderr)[-800:])
    with open(os.path.join(tools, HD_READY), "w", encoding="utf-8") as f:
        f.write(r.stdout.strip() + "\n" + (index or "pypi") + "\n")
    if progress:
        progress(1.0)
    log("AI tools ready: PyTorch " + r.stdout.strip())


# python -I -c HD_RUNNER <site> <script or -> args...: runs a script (or -c code) with the hdtools packages on the path
# A --target folder is no Python environment, so PyTorch's own search misses the NVIDIA libraries (site/nvidia/*/bin):
# their folders are given to Windows first.
HD_RUNNER = ("import sys, os, runpy; site = sys.argv[1]; sys.path.insert(0, site); script = sys.argv[2]\n"
             "for top, dirs, files in os.walk(os.path.join(site, 'nvidia')):\n"
             "    if any(f.lower().endswith('.dll') for f in files):\n"
             "        os.add_dll_directory(top); os.environ['PATH'] = top + os.pathsep + os.environ.get('PATH', '')\n"
             "if script == '-':\n    exec(sys.argv[4])\n"
             "else:\n    sys.argv = [script] + sys.argv[3:]; runpy.run_path(script, run_name='__main__')\n")


def hd_make_ai(d, model, grain="", log=print, progress=None, proc=None):
    proc = {} if proc is None else proc
    if not hd_ai_ready(d):
        raise InstallError("The AI tools are not set up yet.")
    for m in [model] + ([grain] if grain else []):
        if not os.path.isfile(m):
            raise InstallError(f"Model file not found:\n{m}")
    out = hd_folder(d, HD_AI)
    log("Making HD textures with AI from your disc (pictures already made are kept)...")
    try:
        _hd_run([console_python(), "-I", "-c", HD_RUNNER, os.path.join(d, HD_TOOLS, "site"),
                 os.path.join(HERE, "tools", "hdpack.py"), out, "--model", model, "--disc", _hd_disc(d)]
                + (["--grain-model", grain] if grain else []) + _hd_extra(d), log, progress, proc)
    finally:
        _hd_tidy(d, HD_AI)
    hd_switch_on(d, HD_AI)
    log(f"Done: {hd_count(d, HD_AI)} textures, switched on.")


# ---- window -----------------------------------------------------------------------------------------------------
# The launcher holds one page per game (GAMES, at the end of this part): the rail on the left picks the game, the tabs
# on its page pick Play / Settings / Mods. Flat colours only: a plum rail, a neutral dark page, purple for what is
# selected or the main action. Every shape (buttons, switches, icons) is drawn here (art()), no picture files.
LAUNCHER = "Babygames: Rugrats Recomps"
C = {"bg": "#17151c", "field": "#25222d", "hover": "#312d3b", "line": "#322e3b", "edge": "#6d6580", "text": "#f0edf6",
     "muted": "#aba5b8", "off": "#777085", "accent": "#7a48e6", "accent_hi": "#8655ee", "accent_lo": "#6636cc",
     "soft": "#bda6ff", "sel": "#3d2a70", "bad": "#ff9aa8",
     "rail": "#2a1c4c", "rail_hi": "#35245f", "rail_sel": "#46307f", "rail_text": "#d6caf2", "rail_muted": "#ab9bd3"}
FONT, FONT_B = "Segoe UI", "Segoe UI Semibold"


def art(w, h, *parts):
    """A small antialiased picture as PNG bytes. parts, painted in order: ("box", x0, y0, x1, y1, radius, colour),
    ("dot", cx, cy, radius, colour), ("line", width, colour, (x, y), (x, y), ...), ("poly", colour, (x, y), ...) convex,
    ("face", (ox, oy, ux, uy, vx, vy), part): the part in 0-100 units on the slanted side o, o+u, o+u+v, o+v.
    Transparent where nothing is."""
    def dist(p, x, y):
        if p[0] == "box":
            _, x0, y0, x1, y1, r, _ = p
            dx, dy = abs(x - (x0 + x1) / 2) - (x1 - x0) / 2 + r, abs(y - (y0 + y1) / 2) - (y1 - y0) / 2 + r
            return (max(dx, 0) ** 2 + max(dy, 0) ** 2) ** 0.5 + min(max(dx, dy), 0) - r
        if p[0] == "dot":
            return ((x - p[1]) ** 2 + (y - p[2]) ** 2) ** 0.5 - p[3]
        if p[0] == "face":
            ox, oy, ux, uy, vx, vy = p[1]
            det = ux * vy - uy * vx
            x, y = x - ox, y - oy
            return dist(p[2], (x * vy - y * vx) / det * 100, (y * ux - x * uy) / det * 100) * abs(det) ** 0.5 / 100
        if p[0] == "poly":   # corners clockwise
            return max(((x - ax) * (by - ay) - (y - ay) * (bx - ax)) / ((bx - ax) ** 2 + (by - ay) ** 2) ** 0.5
                       for (ax, ay), (bx, by) in zip(p[2:], p[3:] + p[2:3]))
        best = 1e9
        for (ax, ay), (bx, by) in zip(p[3:], p[4:]):
            dx, dy = bx - ax, by - ay
            t = max(0.0, min(1.0, ((x - ax) * dx + (y - ay) * dy) / ((dx * dx + dy * dy) or 1)))
            best = min(best, ((x - ax - t * dx) ** 2 + (y - ay - t * dy) ** 2) ** 0.5)
        return best - p[1] / 2

    def area(p):   # where the part can be: x0, y0, x1, y1
        if p[0] == "box":
            return p[1:5]
        if p[0] == "dot":
            return p[1] - p[3], p[2] - p[3], p[1] + p[3], p[2] + p[3]
        if p[0] == "face":
            ox, oy, ux, uy, vx, vy = p[1]
            x0, y0, x1, y1 = (v / 100 for v in area(p[2]))
            pts, r = [(ox + x * ux + y * vx, oy + x * uy + y * vy) for x in (x0, x1) for y in (y0, y1)], 0
        else:
            pts, r = (p[3:], p[1] / 2) if p[0] == "line" else (p[2:], 0)
        xs, ys = [q[0] for q in pts], [q[1] for q in pts]
        return min(xs) - r, min(ys) - r, max(xs) + r, max(ys) + r

    def colour(p):
        return colour(p[2]) if p[0] == "face" else p[2] if p[0] == "line" else p[1] if p[0] == "poly" else p[-1]

    dots = [(0.0, 0.0, 0.0, 0.0)] * (w * h)
    for p in parts:
        c = bytes.fromhex(colour(p)[1:])
        x0, y0, x1, y1 = area(p)
        for y in range(max(0, int(y0) - 1), min(h, int(y1) + 2)):
            for x in range(max(0, int(x0) - 1), min(w, int(x1) + 2)):
                k = max(0.0, min(1.0, 0.5 - dist(p, x + 0.5, y + 0.5)))
                if k == 1:
                    dots[y * w + x] = (*c, 1.0)
                elif k:
                    r, g, b, a = dots[y * w + x]
                    n = k + a * (1 - k)
                    dots[y * w + x] = (*((c[i] * k + o * a * (1 - k)) / n for i, o in enumerate((r, g, b))), n)
    raw = bytearray()
    for y in range(h):
        raw.append(0)
        for r, g, b, a in dots[y * w:(y + 1) * w]:
            raw += bytes((round(r), round(g), round(b), round(a * 255)))

    def chunk(t, d):
        return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d))
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0)) +
            chunk(b"IDAT", zlib.compress(bytes(raw))) + chunk(b"IEND", b""))



# ---- the Babygames name and logo: our own drawing (no font file, no picture file)
def arc(cx, cy, rx, ry, a0, a1, n=12):
    """Points along an ellipse from angle a0 to a1 (degrees, clockwise on screen, 0 = right)"""
    return tuple((cx + rx * math.cos(math.radians(a0 + (a1 - a0) * i / n)),
                  cy + ry * math.sin(math.radians(a0 + (a1 - a0) * i / n))) for i in range(n + 1))


# Pen strokes of each letter: baseline y = 0, small letters 23 high, 6.4 wide pen; (advance, strokes)
_BOWL = arc(8, -11.5, 8, 8, 0, 360, 20)
LETTERS = {
    "B": (16, [((0, -29), (8, -29), *arc(8, -23, 6.5, 6, -90, 90, 8), (0, -17)),
               ((0, -17), (9, -17), *arc(9, -10.25, 7, 6.75, -90, 90, 8), (0, -3.5), (0, -29))]),
    "a": (16, [_BOWL, ((16, -19.5), (16, -3.5))]),
    "b": (16, [_BOWL, ((0, -30), (0, -3.5))]),
    "y": (16, [((0, -19.5), (8, -5)), ((16, -19.5), (8, -5), (3.5, 4.5), (0, 5.5))]),
    "g": (16, [_BOWL, ((16, -19.5), *arc(8, -1.5, 8, 7.5, 0, 145, 9))]),
    "m": (22, [((0, -19.5), (0, -3.5)), (*arc(5.5, -14, 5.5, 5.5, 180, 360, 9), (11, -3.5)),
               (*arc(16.5, -14, 5.5, 5.5, 180, 360, 9), (22, -3.5))]),
    "e": (16, [((0.5, -11.5), (16, -11.5), *arc(8, -11.5, 8, 8, 0, -310, 18))]),
    "s": (12, [(*arc(6, -15.6, 5.6, 4, -25, -270, 10), *arc(6, -7.5, 6, 4.1, -90, 155, 10))]),
    "R": (15, [((0, -3.5), (0, -29), (8, -29), *arc(8, -22.5, 6.5, 6.5, -90, 90, 8), (0, -16)), ((7, -16), (15, -3.5))]),
    "u": (16, [((0, -19.5), *arc(8, -11.5, 8, 8, 180, 0, 10), (16, -19.5)), ((16, -11.5), (16, -3.5))]),
    "r": (10, [((0, -19.5), (0, -3.5)), arc(7, -12.5, 7, 7, 180, 295, 7)]),
    "t": (11, [((5, -27), *arc(9.5, -8, 4.5, 4.5, 180, 75, 5)), ((0, -19.5), (11, -19.5))]),
    "c": (14, [arc(8, -11.5, 8, 8, -45, -315, 14)]),
    "o": (16, [_BOWL]),
    "p": (16, [_BOWL, ((0, -19.5), (0, 5.5))]),
    "C": (19, [arc(11.5, -16.25, 11.5, 12.75, -48, -312, 16)]),
    "i": (0, [((0, -19.5), (0, -3.5)), ((0, -29), (0, -28.9))]),
    "n": (16, [((0, -19.5), (0, -3.5)), (*arc(8, -11.5, 8, 8, 180, 360, 10), (16, -3.5))]),
    "!": (0, [((0, -29), (0, -14)), ((0, -3.6), (0, -3.5))]),
    " ": (5, []),
}


def wordmark(word, width, face, shade=None):
    """The word in fat toy letters as art() parts; returns (height, parts). With a shade colour the letters get an edge in
    it and bounce a little, without one they stand straight."""
    x, out = 5, ([], [])
    for i, ch in enumerate(word):
        adv, strokes = LETTERS[ch]
        turn, lift = math.radians((-5, 4, -3, 5, -4, 3, -3, 4, -5)[i % 9]), (0, -1.5, 1, -1, 0, -2, 0.5, -1.5, 0)[i % 9]
        if not shade:
            turn = lift = 0
        cos, sin = math.cos(turn), math.sin(turn)
        for s in strokes:
            pts = [(x + adv / 2 + (px - adv / 2) * cos - (py + 11.5) * sin,
                    24 + lift + (px - adv / 2) * sin + (py + 11.5) * cos) for px, py in s]
            for side, d in ((0, 2.2), (1, 0)):
                out[side].append([(px + d * 0.6, py + d) for px, py in pts])
        x += adv + 8
    k = width / (x - 8 + 3.2 + 1.6)
    parts = tuple(("line", 6.4 * k, c, *((px * k, py * k) for px, py in s))
                  for c, strokes in ((shade, out[0]), (face, out[1])) if c for s in strokes)
    return math.ceil(48 * k), parts


def block(s, small=False):
    """The logo, s wide and high: an alphabet block seen from the corner, B and G on the two front sides"""
    k = s / 64
    left, right = (tuple(v * k for v in f) for f in ((1, 13.5, 31, 12.5, 0, 37), (32, 26, 31, -12.5, 0, 37)))
    slab = 13 if small else 11
    B = [((30, 26), (56, 26), *arc(56, 37, 13, 11, -90, 90, 8), (40, 48)),
         ((40, 48), (58, 48), *arc(58, 61, 14, 13, -90, 90, 8), (30, 74)), ((40, 26), (40, 74))]
    G = [(*arc(50, 50, 22, 25, -42, -335, 20), (71, 54), (54, 54)), ((66, 26), (66, 38))]
    parts = [("poly", "#efd3b0", *((x * k, y * k) for x, y in ((32, 1), (63, 13.5), (32, 26), (1, 13.5))))]
    for f, frame, dark, paper, strokes in ((left, "#8a5cf0", "#5a2fb8", "#fbf8f2", B), (right, "#5b9a35", "#386a1c", "#e6e0d6", G)):
        parts.append(("face", f, ("box", 0, 0, 100, 100, 0, frame)))
        m = 9 if small else 14
        parts.append(("face", f, ("box", m, m, 100 - m, 100 - m, 3, paper)))
        for c, d in ((dark, 3),) * (not small) + ((frame if not small else dark, 0),):
            parts += [("face", f, ("line", slab, c, *((x + d, y + d) for x, y in q))) for q in strokes]
    return tuple(parts)


class Ui:
    """The window's look: scale, pictures, ttk styles, and the few widgets ttk has no match for."""

    def __init__(self, root, tk, ttk):
        self.root, self.tk, self.ttk = root, tk, ttk
        self.k = max(1.0, root.winfo_fpixels("1i") / 96)   # display scaling: sizes below are for 100%
        self.pics = {}
        self.styles()
        self.wheel()

    def px(self, n):
        return round(n * self.k)

    def pic(self, w, h, *parts):
        key = (w, h, parts)
        if key not in self.pics:
            k = self.k

            def grow(p):
                if p[0] == "face":
                    return ("face", tuple(v * k for v in p[1]), p[2])
                if p[0] == "poly":
                    return p[:2] + tuple((x * k, y * k) for x, y in p[2:])
                if p[0] == "line":
                    return ("line", p[1] * k, p[2]) + tuple((x * k, y * k) for x, y in p[3:])
                return (p[0],) + tuple(v * k for v in p[1:-1]) + (p[-1],)
            self.pics[key] = self.tk.PhotoImage(master=self.root, data=base64.b64encode(
                art(self.px(w), self.px(h), *(grow(p) for p in parts))))
        return self.pics[key]

    def box(self, fill, edge=None, wide=1, r=5):
        """A rounded box, stretched by ttk. ttk repeats the middle to fill the space: a big one means few repeats (a 4 px
        middle made the window take a second to draw). Elements using it pass width / height, else 28 is their minimum."""
        if not edge:
            return self.pic(28, 28, ("box", 0, 0, 28, 28, r, fill))
        return self.pic(28, 28, ("box", 0, 0, 28, 28, r, edge), ("box", wide, wide, 28 - wide, 28 - wide, r - wide, fill))

    def switch(self, on, focus=False, dim=False):
        body = C["accent"] if on else C["off"] if dim else C["edge"]
        ring = (("box", 0, 0, 40, 24, 12, C["soft"]), ("box", 1.5, 1.5, 38.5, 22.5, 10.5, C["bg"])) if focus else ()
        return self.pic(40, 24, *ring, ("box", 3, 3, 37, 21, 9, body), ("dot", 28 if on else 12, 12, 6, "#ffffff"))

    def disc(self, colour, size=26):
        """A game's mark in the rail: a disc with a label in the game's colour"""
        m = size / 2
        return self.pic(size, size, ("dot", m, m, m, "#ded8ec"), ("dot", m, m, m * 0.84, colour),
                        ("dot", m, m, m * 0.36, "#ded8ec"), ("dot", m, m, m * 0.17, C["rail"]))

    def icons(self):
        """The window's icon, drawn for each size Windows asks for (title bar, taskbar, Alt+Tab)"""
        return [self.tk.PhotoImage(master=self.root, data=base64.b64encode(art(s, s, *block(s, s < 40))))
                for s in (64, 48, 32, 24, 16)]

    def styles(self):
        st, px = self.ttk.Style(self.root), self.px
        st.theme_use("clam")
        bg, field, text, muted = C["bg"], C["field"], C["text"], C["muted"]
        self.root.configure(bg=bg)
        st.configure(".", background=bg, foreground=text, font=(FONT, 10), bordercolor=C["line"], lightcolor=bg,
                     darkcolor=bg, troughcolor=field, focuscolor=bg, fieldbackground=field, insertcolor=text,
                     selectbackground=C["accent"], selectforeground="#ffffff")
        st.map(".", background=[], foreground=[("disabled", C["off"])])
        for name, bgc, fg, font in (
                ("Muted.TLabel", bg, muted, (FONT, 10)), ("Ok.TLabel", bg, C["soft"], (FONT, 10)),
                ("Bad.TLabel", bg, C["bad"], (FONT, 10)), ("Title.TLabel", bg, text, (FONT_B, 21)),
                ("Head.TLabel", bg, text, (FONT_B, 12)), ("Section.TLabel", bg, muted, (FONT_B, 10)),
                ("Brand.TLabel", C["rail"], "#ffffff", (FONT_B, 17)),
                ("Rail.TLabel", C["rail"], C["rail_muted"], (FONT, 9))):
            st.configure(name, background=bgc, foreground=fg, font=font)
        st.configure("Rail.TFrame", background=C["rail"])
        st.configure("Line.TFrame", background=C["line"])

        def button(name, normal, active, pressed, disabled, fg, fg_off, font, pad, focus, back=bg, edge=None, fg_hi=None):
            el = name + ".bg"
            st.element_create(el, "image", self.box(normal, edge), ("disabled", self.box(disabled)),
                              ("pressed", self.box(pressed)), ("focus", self.box(active, focus, 2)),
                              ("active", self.box(active)), border=px(6), padding=0, sticky="nswe", width=px(16), height=px(16))
            st.layout(name, [(el, {"sticky": "nswe", "children": [("Button.padding", {"sticky": "nswe", "children": [
                ("Button.label", {"sticky": "nswe"})]})]})])
            st.configure(name, background=back, foreground=fg, font=font, padding=(px(pad[0]), px(pad[1])), anchor="center")
            st.map(name, background=[], foreground=[("disabled", fg_off)] + ([("active", fg_hi)] if fg_hi else []))
        off, a = C["off"], (C["accent"], C["accent_hi"], C["accent_lo"])
        button("TButton", field, C["hover"], C["line"], bg, text, off, (FONT, 10), (16, 8), C["soft"])
        button("Go.TButton", *a, field, "#ffffff", off, (FONT_B, 10), (22, 8), "#ffffff")
        button("Play.TButton", *a, field, "#ffffff", off, (FONT_B, 16), (56, 13), "#ffffff")
        button("Quiet.TButton", bg, field, C["line"], bg, muted, off, (FONT, 10), (14, 8), C["soft"], fg_hi=text)
        button("Fold.TButton", bg, field, C["line"], bg, text, off, (FONT_B, 12), (2, 5), C["soft"])

        # Radio buttons drawn as tabs: a game in the rail, a page of the game, a settings category
        def tabs(name, imgs, font, pad, fg, fg_sel, back, border):
            el = name + ".bg"
            st.element_create(el, "image", imgs["off"], ("selected", "focus", imgs["selfocus"]), ("selected", imgs["sel"]),
                              ("focus", imgs["focus"]), ("active", imgs["active"]), border=border, padding=0, sticky="nswe",
                              width=px(16), height=px(16))
            st.layout(name, [(el, {"sticky": "nswe", "children": [("Radiobutton.padding", {"sticky": "nswe", "children": [
                ("Radiobutton.label", {"sticky": "nswe"})]})]})])
            st.configure(name, background=back, foreground=fg, font=font, padding=tuple(px(p) for p in pad), anchor="w")
            st.map(name, background=[], foreground=[("selected", fg_sel), ("active", fg_sel)])

        def fills(back, active, sel):
            return {"off": self.box(back), "active": self.box(active), "sel": self.box(sel),
                    "focus": self.box(active, C["soft"], 2), "selfocus": self.box(sel, C["soft"], 2)}

        def under(line, ring=None):
            parts = (("box", 0, 0, 16, 16, 5, ring), ("box", 1.5, 1.5, 14.5, 14.5, 3.5, bg)) if ring else ()
            return self.pic(16, 16, *parts, *((("box", 0, 13, 16, 16, 0, line),) if line else ()),
                            *(() if parts or line else (("box", 0, 0, 16, 16, 0, bg),)))
        tabs("Game.TRadiobutton", fills(C["rail"], C["rail_hi"], C["rail_sel"]), (FONT_B, 11), (11, 11), C["rail_text"],
             "#ffffff", C["rail"], px(6))
        tabs("Page.TRadiobutton", {"off": under(None), "active": under(C["edge"]), "sel": under(C["accent_hi"]),
                                   "focus": under(None, C["soft"]), "selfocus": under(C["accent_hi"], C["soft"])},
             (FONT_B, 11), (2, 10), muted, text, bg, px(5))
        tabs("Side.TRadiobutton", fills(bg, field, C["sel"]), (FONT, 10), (12, 8), muted, "#ffffff", bg, px(6))

        # Check buttons drawn as switches
        st.element_create("Switch.dot", "image", self.switch(0), ("disabled", "selected", self.switch(1, dim=True)),
                          ("disabled", self.switch(0, dim=True)), ("selected", "focus", self.switch(1, True)),
                          ("focus", self.switch(0, True)), ("selected", self.switch(1)), sticky="w")
        st.layout("TCheckbutton", [("Checkbutton.padding", {"sticky": "nswe", "children": [
            ("Switch.dot", {"side": "left", "sticky": "w"}), ("Checkbutton.label", {"side": "left", "sticky": "w"})]})])
        st.configure("TCheckbutton", padding=0, background=bg)
        st.map("TCheckbutton", background=[], foreground=[("disabled", off)])

        # Text fields and drop-downs
        for el, idle, extra in (("In.bg", self.box(bg, C["edge"]), ()), ("Drop.bg", self.box(field), (("active", self.box(C["hover"])),))):
            st.element_create(el, "image", idle, ("disabled", self.box(field)), ("focus", self.box(field, C["soft"], 2)), *extra,
                              border=px(6), padding=0, sticky="nswe", width=px(16), height=px(16))
        st.layout("TEntry", [("In.bg", {"sticky": "nswe", "children": [("Entry.padding", {"sticky": "nswe", "children": [
            ("Entry.textarea", {"sticky": "nswe"})]})]})])
        st.configure("TEntry", padding=(px(10), px(7)), fieldbackground=bg, background=bg)
        chev = ("line", 1.6, muted, (3, 5.5), (7, 9.5), (11, 5.5))
        st.element_create("Drop.chev", "image", self.pic(24, 14, chev), sticky="e")
        st.layout("TCombobox", [("Drop.bg", {"sticky": "nswe", "children": [
            ("Drop.chev", {"side": "right", "sticky": ""}), ("Combobox.padding", {"sticky": "nswe", "children": [
                ("Combobox.textarea", {"sticky": "nswe"})]})]})])
        st.configure("TCombobox", padding=(px(12), px(7), px(2), px(7)), background=bg)
        st.map("TCombobox", background=[], fieldbackground=[], foreground=[("disabled", off)],
               selectbackground=[("readonly", field), ("!focus", field)], selectforeground=[("readonly", text)])
        st.configure("ComboboxPopdownFrame", borderwidth=1, relief="solid", bordercolor=C["edge"], background=field)
        for k, v in (("background", field), ("foreground", text), ("selectBackground", C["accent"]), ("borderWidth", 0),
                     ("selectForeground", "#ffffff"), ("font", (FONT, 10)), ("highlightThickness", 0), ("activeStyle", "none")):
            self.root.option_add("*TCombobox*Listbox." + k, v)

        st.configure("Treeview", background=bg, fieldbackground=bg, foreground=text, bordercolor=C["line"], lightcolor=bg,
                     darkcolor=bg, rowheight=px(34), font=(FONT, 10), borderwidth=0)
        st.map("Treeview", background=[("selected", C["sel"])], foreground=[("selected", "#ffffff")])
        st.layout("Treeview", [("Treeview.treearea", {"sticky": "nswe"})])
        st.layout("Treeview.Item", [("Treeitem.padding", {"sticky": "nswe", "children": [
            ("Treeitem.image", {"side": "left", "sticky": ""}), ("Treeitem.text", {"side": "left", "sticky": ""})]})])
        st.configure("Treeview.Item", padding=(px(6), 0, 0, 0))
        st.configure("Treeview.Heading", background=bg, foreground=muted, bordercolor=bg, lightcolor=bg, darkcolor=bg,
                     relief="flat", font=(FONT, 9), padding=(px(4), px(5)))
        st.map("Treeview.Heading", background=[])
        st.element_create("Thin.thumb", "image", self.pic(10, 16, ("box", 2, 0, 8, 16, 3, C["edge"])),
                          ("active", self.pic(10, 16, ("box", 2, 0, 8, 16, 3, muted))), border=(0, px(4)), sticky="ns")
        st.layout("Vertical.TScrollbar", [("Vertical.Scrollbar.trough", {"sticky": "ns", "children": [
            ("Thin.thumb", {"expand": 1, "sticky": "nswe"})]})])
        st.configure("Vertical.TScrollbar", troughcolor=bg, bordercolor=bg, background=bg, borderwidth=0)
        st.configure("Horizontal.TProgressbar", troughcolor=field, background=C["accent_hi"], bordercolor=field,
                     lightcolor=C["accent_hi"], darkcolor=C["accent_hi"], thickness=px(6))

    # -- helpers
    def label(self, parent, text="", style="TLabel", wrap=False, **kw):
        w = self.ttk.Label(parent, text=text, style=style, justify="left", **kw)
        if wrap:   # the text follows the width the layout gives it
            w.bind("<Configure>", lambda e: w.config(wraplength=max(e.width, 80)))
        return w

    def line(self, parent):
        return self.ttk.Frame(parent, style="Line.TFrame", height=max(1, self.px(1)))

    def tab_row(self, parent, style, names, pick, side="left", gap=0, **kw):
        """Radio buttons as tabs; arrow keys move along the row. Returns (variable, buttons)."""
        var, btns = self.tk.StringVar(), []

        def step(i, d):
            b = btns[(i + d) % len(btns)]
            b.focus_set()
            b.invoke()
            return "break"
        for i, (key, text) in enumerate(names):
            b = self.ttk.Radiobutton(parent, text=text, value=key, variable=var, style=style, command=lambda k=key: pick(k), **kw)
            b.pack(side=side, fill="x" if side == "top" else "none",
                   **({"pady": (0, gap)} if side == "top" else {"padx": (0, gap)}))
            for keys, d in (("<Left>", -1), ("<Up>", -1), ("<Right>", 1), ("<Down>", 1)):
                b.bind(keys, lambda e, i=i, d=d: step(i, d))
            btns.append(b)
        return var, btns

    def scroller(self, parent):
        """A frame that scrolls when it is taller than its place; its bar shows only then. Returns (outer, inner)."""
        outer = self.ttk.Frame(parent)
        cv = self.tk.Canvas(outer, bg=C["bg"], highlightthickness=0, bd=0, yscrollincrement=self.px(12))
        sb = self.ttk.Scrollbar(outer, orient="vertical", command=cv.yview)
        inner = self.ttk.Frame(cv)
        item = cv.create_window(0, 0, window=inner, anchor="nw")
        outer.columnconfigure(0, weight=1)
        outer.rowconfigure(0, weight=1)
        outer.columnconfigure(1, minsize=self.px(12))   # room for the bar, so the page does not shift when it shows
        cv.grid(row=0, column=0, sticky="nswe")

        def fit(e=None):
            need, have = inner.winfo_reqheight(), cv.winfo_height()
            cv.itemconfig(item, width=cv.winfo_width(), height=max(need, have))
            cv.config(scrollregion=(0, 0, cv.winfo_width(), max(need, have)))
            outer.can_scroll = need > have > 1
            if outer.can_scroll:
                sb.grid(row=0, column=1, sticky="ns")
            else:
                sb.grid_remove()
                cv.yview_moveto(0)
        cv.config(yscrollcommand=sb.set)
        cv.bind("<Configure>", fit)
        inner.bind("<Configure>", fit)
        outer.canvas, outer.inner, outer.can_scroll = cv, inner, False
        return outer, inner

    def wheel(self):
        """The wheel scrolls the page under the pointer (never a drop-down's value), and keyboard focus stays in view."""
        self.root.unbind_class("TCombobox", "<MouseWheel>")

        def owner(w):
            if "popdown" in str(w):
                return None
            while w and not isinstance(w, str):
                if getattr(w, "can_scroll", False):
                    return w
                w = w.master
            return None

        def turn(e):
            o = owner(e.widget)
            if o and not isinstance(e.widget, (self.tk.Text, self.ttk.Treeview)):
                o.canvas.yview_scroll(int(-e.delta / 120 * 4) or (-1 if e.delta > 0 else 1), "units")

        def seen(e):
            o = owner(e.widget)
            if o and e.widget is not o.canvas:
                y, h = e.widget.winfo_rooty() - o.inner.winfo_rooty(), e.widget.winfo_height()
                top, full, have = o.canvas.canvasy(0), o.inner.winfo_height(), o.canvas.winfo_height()
                m = self.px(24)
                if y - m < top:
                    o.canvas.yview_moveto(max(0, y - m) / full)
                elif y + h + m > top + have:
                    o.canvas.yview_moveto((y + h + m - have) / full)
        self.root.bind_all("<MouseWheel>", turn)
        self.root.bind_all("<FocusIn>", seen, add="+")


# One control per settings row. get() gives the ini value; a value the table does not list (a hand-edited ini) is kept
# until the player changes it.
SWITCH_OFF = ("Off", "Original", "Hidden", "Default")   # two-way rows whose 0 means this are shown as a switch


class Setting:
    def __init__(self, ui, parent, row, changed):
        self.row, self.changed, self.v = row, changed, row[4]
        self.frame = ui.ttk.Frame(parent)
        names = row[6]
        if row[5] == BOOL and isinstance(names, list) and names[0] in SWITCH_OFF:
            self.kind, self.var = "switch", ui.tk.IntVar()
            self.w = ui.ttk.Checkbutton(self.frame, variable=self.var, command=lambda: self.pick(self.var.get()))
        elif row[5] == VOL:
            self.kind, self.ui = "slider", ui
            self.w = ui.tk.Canvas(self.frame, width=ui.px(170), height=ui.px(24), bg=C["bg"], highlightthickness=0, bd=0,
                                  takefocus=1, cursor="hand2")
            self.num = ui.label(self.frame, width=5, anchor="e")
            self.num.pack(side="right")
            for ev in ("<Button-1>", "<B1-Motion>"):
                self.w.bind(ev, self.drag)
            for key, d in (("<Left>", -10), ("<Down>", -10), ("<Right>", 10), ("<Up>", 10)):
                self.w.bind(key, lambda e, d=d: self.nudge(d))
            for ev in ("<FocusIn>", "<FocusOut>"):
                self.w.bind(ev, lambda e: self.show(), add="+")
        else:
            self.kind, self.vals = "list", list(row[5])
            self.w = ui.ttk.Combobox(self.frame, state="readonly", width=22, font=(FONT, 10))
            self.w.bind("<<ComboboxSelected>>", lambda e: self.pick(self.vals[self.w.current()]))
        self.w.pack(side="left")

    def get(self):
        return self.v

    def set(self, v):
        self.v = v
        if self.kind == "list":
            self.vals = list(self.row[5]) + ([] if v in self.row[5] else [v])
            self.w.config(values=[value_text(self.row, x) for x in self.vals])
        self.show()

    def pick(self, v):
        if v != self.v:
            self.v = v
            self.show()
            self.changed()

    def show(self):
        if self.kind == "list":
            self.w.current(self.vals.index(self.v))
            self.w.selection_clear()
        elif self.kind == "switch":
            self.var.set(1 if self.v else 0)
            self.w.config(text="  " + value_text(self.row, self.v))
        else:
            self.num.config(text=value_text(self.row, self.v))
            p, w = self.ui.px, self.w
            focus = w.focus_get() is w
            a, b, y = p(9), int(w["width"]) - p(9), p(12)
            x = a + (b - a) * max(0, min(100, self.v)) / 100
            w.delete("all")
            w.create_line(a, y, b, y, fill=C["edge"], width=p(4), capstyle="round")
            if self.v > 0:
                w.create_line(a, y, x, y, fill=C["accent_hi"], width=p(4), capstyle="round")
            w.create_image(x, y, image=self.ui.pic(18, 18, ("dot", 9, 9, 9, C["soft"] if focus else C["bg"]),
                                                   ("dot", 9, 9, 7, "#ffffff")))

    def drag(self, e):
        p = self.ui.px
        self.w.focus_set()
        self.pick(max(0, min(100, round((e.x - p(9)) / (int(self.w["width"]) - 2 * p(9)) * 10) * 10)))

    def nudge(self, d):
        self.pick(max(0, min(100, (self.v + d) // 10 * 10 if d > 0 else -(-(self.v + d) // 10) * 10)))
        return "break"


def dark_titlebar(root):
    try:
        hwnd = ctypes.windll.user32.GetParent(root.winfo_id())
        on = ctypes.c_int(1)
        ctypes.windll.dwmapi.DwmSetWindowAttribute(hwnd, 20, ctypes.byref(on), 4)  # DWMWA_USE_IMMERSIVE_DARK_MODE
    except (AttributeError, OSError):
        pass


def reptar_page(ui, parent, hooks):
    """The Search for Reptar page: title, Play / Settings / Mods. Fills hooks with what the window calls: "select"
    (tab number, settings category number or None), "ra" (open the login), "leaving" (False = the player stays)."""
    from tkinter import filedialog, messagebox
    tk, ttk, root, px = ui.tk, ui.ttk, ui.root, ui.px
    q = queue.Queue()
    busy = {"on": False}

    def ini_file():
        d = installed_dir()
        return os.path.join(d, "rugrats.ini") if d else ""

    ui.label(parent, "Search for Reptar" + (" - TempleOS Edition" if TOS_EDITION else ""), "Title.TLabel").pack(anchor="w")
    tabrow = ttk.Frame(parent)
    tabrow.pack(fill="x", pady=(px(10), 0))
    ui.line(parent).pack(fill="x")
    stack = ttk.Frame(parent)
    stack.pack(fill="both", expand=True)
    stack.columnconfigure(0, weight=1)
    stack.rowconfigure(0, weight=1)
    play_outer, play_tab = ui.scroller(stack)
    set_tab, mod_tab = ttk.Frame(stack), ttk.Frame(stack)
    tab_pages = {"Play": play_outer, "Settings": set_tab, "Mods": mod_tab}

    def show_page(name):
        page_var.set(name)
        for n, p in tab_pages.items():   # hidden pages leave the layout, so the Tab key never lands on them
            if n == name:
                p.grid(row=0, column=0, sticky="nswe")
            else:
                p.grid_remove()
    page_var, _ = ui.tab_row(tabrow, "Page.TRadiobutton", [(n, n) for n in tab_pages], show_page, gap=px(22))

    # -- Play page
    top = ttk.Frame(play_tab)
    top.pack(fill="x", pady=(px(24), 0))
    play_btn = ttk.Button(top, text="Play", style="Play.TButton")
    play_btn.pack(side="left")
    said = ttk.Frame(top)
    said.pack(side="left", fill="x", expand=True, padx=(px(20), 0))
    status = ui.label(said, style="Head.TLabel")
    status.pack(anchor="w")
    status2 = ui.label(said, style="Muted.TLabel", wrap=True)
    status2.pack(fill="x")
    bar = ttk.Progressbar(play_tab, maximum=1.0)

    facts = ttk.Frame(play_tab)
    facts.columnconfigure(1, weight=1)
    fact, fact_name = {}, {}
    for r, name in enumerate(("Game version", "Disc image", "Installed in")):
        fact_name[name] = ui.label(facts, name, "Muted.TLabel")
        fact_name[name].grid(row=r, column=0, sticky="nw", padx=(0, px(24)), pady=px(3))
        fact[name] = ui.label(facts, wrap=True)
        fact[name].grid(row=r, column=1, sticky="ew", pady=px(3))
    acts = ttk.Frame(play_tab)
    folder_btn = ttk.Button(acts, text="Open game folder", command=lambda: os.startfile(installed_dir()))
    lnk_btn = ttk.Button(acts, text="Create shortcut...")
    steam_btn = ttk.Button(acts, text="Add to Steam")
    for b in (folder_btn, lnk_btn, steam_btn):
        b.pack(side="left", padx=(0, px(8)))
    unin_btn = ttk.Button(acts, text="Uninstall...", style="Quiet.TButton")
    unin_btn.pack(side="right")
    tos_btns = []
    tos_row = ttk.Frame(play_tab)
    if TOS_EDITION:
        tos_btns.append(ttk.Button(tos_row, text="Play in TempleOS"))
        tos_btns[0].pack(side="left")
        ui.label(tos_row, "Experimental, needs VMware Workstation", "Muted.TLabel").pack(side="left", padx=px(12))

    # -- install options (on the Play page; folded away once the game is installed)
    fold = {"open": False, "was": False}
    inst_head = ttk.Frame(play_tab)
    fold_btn = ttk.Button(inst_head, text="Reinstall or update", style="Fold.TButton", compound="left")
    inst_title = ui.label(inst_head, "Install options", "Head.TLabel")
    inst_tab = ttk.Frame(play_tab)
    disc_var = tk.StringVar()
    dest_var = tk.StringVar(value=cfg_load().get("install_dir") or default_install_dir())
    cc_var = tk.StringVar(value=cfg_load().get("cc") or find_cc() or "")
    copy_var = tk.IntVar(value=0)
    ui.label(inst_tab, (
        "The game itself is not included. Pick your own disc image of Rugrats: Search for Reptar: the American, "
        "European, French, German, Italian, Dutch or Spanish one. The game is in the language of the disc. "
        "It is checked (SHA1), then the PC version is built from it. The disc image is only read, never changed."),
        "Muted.TLabel", wrap=True).grid(row=0, column=0, columnspan=3, sticky="ew", pady=(0, px(12)))

    def pick_disc():
        p = filedialog.askopenfilename(title="Your Rugrats: Search for Reptar disc image",
                                       filetypes=[("PS1 disc image", "*.bin *.cue *.chd"), ("All files", "*.*")])
        if p:
            disc_var.set(os.path.normpath(p))

    def pick_dest():
        p = filedialog.askdirectory(title="Install folder")
        if p:
            dest_var.set(os.path.normpath(p))

    def pick_cc():
        p = filedialog.askopenfilename(title="clang.exe", filetypes=[("clang", "clang*.exe"), ("Programs", "*.exe")])
        if p:
            cc_var.set(os.path.normpath(p))

    for r, (label, var, cmd) in enumerate([("Disc image (.bin, .cue, .chd)", disc_var, pick_disc),
                                           ("Install folder", dest_var, pick_dest),
                                           ("Compiler (clang)", cc_var, pick_cc)], start=1):
        ui.label(inst_tab, label).grid(row=r, column=0, sticky="w", padx=(0, px(16)), pady=px(4))
        ttk.Entry(inst_tab, textvariable=var, font=(FONT, 10)).grid(row=r, column=1, sticky="ew", pady=px(4))
        ttk.Button(inst_tab, text="Browse...", command=cmd).grid(row=r, column=2, padx=(px(8), 0), pady=px(4))
    ttk.Checkbutton(inst_tab, variable=copy_var, text="  Copy the disc image into the install folder").grid(
        row=4, column=1, columnspan=2, sticky="w", pady=(px(8), 0))
    ui.label(inst_tab, "About 600 MB. Otherwise the image must stay where it is. A .chd is always unpacked there.",
             "Muted.TLabel", wrap=True).grid(row=5, column=1, columnspan=2, sticky="ew")
    inst_btn = ttk.Button(inst_tab, text="Check disc and reinstall / update")
    inst_btn.grid(row=6, column=1, sticky="w", pady=(px(12), 0))
    inst_tab.columnconfigure(1, weight=1)
    logbox = tk.Text(play_tab, height=7, state="disabled", wrap="word", font=("Consolas", 9), bg=C["field"],
                     fg=C["muted"], relief="flat", bd=0, highlightthickness=0, padx=px(10), pady=px(8),
                     selectbackground=C["accent"], selectforeground="#ffffff")
    keys_row = ttk.Frame(play_tab)
    keys_row.pack(side="bottom", fill="x", pady=(px(16), px(18)))
    ui.label(keys_row, "In game", "Section.TLabel").pack(side="left", padx=(0, px(18)))
    for key, what in (("F1", "options"), ("F5 / F7", "quick save / load"), ("F11", "fullscreen"), ("Esc", "quit")):
        ui.label(keys_row, key).pack(side="left", padx=(0, px(5)))
        ui.label(keys_row, what, "Muted.TLabel").pack(side="left", padx=(0, px(20)))

    def fold_set(is_open):
        fold["open"] = is_open
        pts = ((3, 5), (7, 9), (11, 5)) if is_open else ((5, 3), (9, 7), (5, 11))
        fold_btn.config(image=ui.pic(20, 14, ("line", 1.6, C["muted"], *pts)))
        if is_open:
            inst_tab.pack(fill="x", padx=(0, px(4)), pady=(px(8), 0), after=inst_head)
        else:
            inst_tab.pack_forget()
    fold_btn.config(command=lambda: fold_set(not fold["open"]))

    def log(s):
        if not logbox.winfo_manager():   # the log shows up with its first line
            logbox.pack(fill="both", expand=True, pady=(px(16), 0))
        logbox.config(state="normal")
        logbox.insert("end", s + "\n")
        logbox.see("end")
        logbox.config(state="disabled")

    def working(head, text):
        """The game page while something runs: what it is, and nothing that would disturb it"""
        status.config(text=head)
        status2.config(text=text)
        for b in [play_btn, inst_btn, unin_btn, steam_btn] + tos_btns:
            b.config(state="disabled")

    def start_install():
        if busy["on"]:
            return
        if not disc_var.get().strip():
            pick_disc()
            if not disc_var.get().strip():
                return
        busy["on"] = True
        working("Installing", "Checking your disc, then building the game from it. This takes a moment.")
        bar.config(mode="determinate", value=0)
        bar.pack(fill="x", pady=(px(18), 0), after=top)
        play_outer.canvas.yview_moveto(0)
        args = (disc_var.get().strip(), dest_var.get().strip() or default_install_dir(), cc_var.get().strip(),
                bool(copy_var.get()))

        def work():
            try:
                install(*args, log=lambda s: q.put(("log", s)), progress=lambda f: q.put(("bar", f)))
                q.put(("done", None))
            except InstallError as e:
                q.put(("fail", str(e)))
            except Exception as e:  # show anything unexpected instead of dying silently
                q.put(("fail", f"{type(e).__name__}: {e}"))
        threading.Thread(target=work, daemon=True).start()

    inst_btn.config(command=start_install)

    # -- Settings page: categories on the left, the rows, and on the right what the row under the pointer does
    sbar = ttk.Frame(set_tab)
    sbar.pack(side="bottom", fill="x", pady=(px(12), px(16)))
    ui.line(set_tab).pack(side="bottom", fill="x")
    cats = ttk.Frame(set_tab)
    cats.pack(side="left", fill="y", pady=(px(18), 0), padx=(0, px(24)))
    about = ttk.Frame(set_tab, width=px(224))
    about.pack(side="right", fill="y", pady=(px(24), 0), padx=(px(16), 0))
    about.pack_propagate(False)
    mid = ttk.Frame(set_tab)
    mid.pack(side="left", fill="both", expand=True)
    mid.columnconfigure(0, weight=1)
    mid.rowconfigure(0, weight=1)
    hint_name = ui.label(about, "About a setting", "Head.TLabel", wrap=True)
    hint_name.pack(fill="x")
    hint = ui.label(about, "Point at a setting to see what it does.", "Muted.TLabel", wrap=True)
    hint.pack(fill="x", pady=(px(6), 0))
    hint_def = ui.label(about, wrap=True)
    hint_def.pack(fill="x", pady=(px(12), 0))
    lit = {"w": None}

    def explain(lab, name, text, default):
        if lit["w"] is not lab:
            if lit["w"]:
                lit["w"].config(style="TLabel")
            lab.config(style="Ok.TLabel")
            lit["w"] = lab
        hint_name.config(text=name)
        hint.config(text=text)
        hint_def.config(text="Default: " + default if default else "")

    pages, outers = {}, {}
    for t in TABS:
        outers[t], pages[t] = ui.scroller(mid)
        pages[t].columnconfigure(0, minsize=px(196))   # the controls line up from category to category
        pages[t].columnconfigure(1, weight=1)

    def show_cat(t):
        cat_var.set(t)
        for n, o in outers.items():
            if n == t:
                o.grid(row=0, column=0, sticky="nswe")
            else:
                o.grid_remove()
    cat_var, _ = ui.tab_row(cats, "Side.TRadiobutton", [(t, t) for t in TABS], show_cat, side="top", gap=px(2), width=13)

    def add_row(page, name, make, text, default="", section=""):
        """Label left, control right of it; pointing at either (or focusing the control) explains it."""
        r = page.grid_size()[1]
        if section:
            ui.label(page, section, "Section.TLabel").grid(row=r, column=0, columnspan=2, sticky="w",
                                                           pady=(px(18 if r == 0 else 22), px(4)))
            r += 1
        lab = ui.label(page, name)
        lab.grid(row=r, column=0, sticky="w", padx=(0, px(20)), pady=(px(18 if r == 0 else 4), px(4)))
        w, focus = make(page)
        w.grid(row=r, column=1, sticky="w", pady=(px(18 if r == 0 else 4), px(4)))
        page.rowconfigure(r, minsize=px(52 if r == 0 else 38))
        for x in [lab, w] + w.winfo_children():
            x.bind("<Enter>", lambda e: explain(lab, name, text, default), add="+")
        focus.bind("<FocusIn>", lambda e: explain(lab, name, text, default), add="+")

    rows, base = [], []   # the controls, and the values they had when loaded or saved
    for srow in SETTINGS:
        def make(page, srow=srow):
            s = Setting(ui, page, srow, lambda: settings_dirty())
            rows.append(s)
            return s.frame, s.w
        add_row(pages[srow[0]], srow[1], make, srow[7], value_text(srow, srow[4]),
                SECTIONS.get(srow[1], "").replace(srow[0], ""))   # no "Audio" heading on the Audio page

    def dialog(title, text, wide):
        dlg = tk.Toplevel(root)
        dlg.withdraw()
        dlg.title(title)
        dlg.configure(bg=C["bg"])
        dlg.transient(root)
        dlg.resizable(False, False)
        body = ttk.Frame(dlg)
        body.pack(padx=px(24), pady=px(20))
        ttk.Label(body, wraplength=px(wide), justify="left", style="Muted.TLabel", text=text).grid(
            row=0, column=0, columnspan=3, sticky="w", pady=(0, px(12)))
        return dlg, body

    def dialog_show(dlg, focus):
        dlg.update_idletasks()
        x = root.winfo_rootx() + (root.winfo_width() - dlg.winfo_reqwidth()) // 2
        y = root.winfo_rooty() + (root.winfo_height() - dlg.winfo_reqheight()) // 2
        dlg.geometry(f"+{max(x, 0)}+{max(y, 0)}")
        dark_titlebar(dlg)
        dlg.deiconify()
        dlg.grab_set()
        focus.focus_set()

    def bindings_dialog():
        ini = ini_file()
        if not ini:
            messagebox.showinfo(APP, "Install the game first.")
            return
        keys, pads = bindings_load(ini)
        dlg, body = dialog("Control Bindings", (
            "One keyboard key and one controller button per PS1 button. Click a key to change it, then press the new "
            "key (Esc cancels). Taking a key or button that is already used swaps the two. Reserved: Esc, Tab, "
            "F1-F12, J/L/I/K; L3 / R3 / PS and the right stick can't be bound. The game's F1 menu has the same page "
            "(there you can press the controller button too)."), 520)
        for c, t in enumerate(("PS1 button", "Keyboard", "Controller")):
            ttk.Label(body, text=t, style="Section.TLabel").grid(row=1, column=c, sticky="w", padx=(0, px(16)), pady=(0, px(4)))
        kbtn, pcb = [], []
        msg = ttk.Label(body, style="Ok.TLabel", text="")
        waiting = [None]
        pad_ids = [p[0] for p in PAD_BUTTONS]

        def show():
            for i in range(len(BINDINGS)):
                kbtn[i].config(text="Press a key..." if waiting[0] == i else key_name(keys[i]),
                               style="Go.TButton" if waiting[0] == i else "TButton")
                pcb[i].current(pad_ids.index(pads[i]))

        def on_key(e):
            i = waiting[0]
            if i is None:
                return None
            vk = e.keycode
            if vk == 0x1B:
                waiting[0] = None
            elif key_reserved(vk):
                msg.config(text="That key is reserved (Esc, Tab, F1-F12, J/L/I/K). Try another.")
                return "break"
            else:
                binding_swap(keys, i, vk)
                waiting[0] = None
                msg.config(text="")
            show()
            return "break"

        def wait_key(i):
            waiting[0] = i
            msg.config(text="")
            show()
            dlg.focus_set()

        def pad_pick(i):
            binding_swap(pads, i, pad_ids[pcb[i].current()])
            show()

        for i, b in enumerate(BINDINGS):
            ttk.Label(body, text=b[0]).grid(row=2 + i, column=0, sticky="w", padx=(0, px(16)), pady=px(2))
            kb = ttk.Button(body, width=18, command=lambda i=i: wait_key(i))
            kb.grid(row=2 + i, column=1, sticky="w", padx=(0, px(16)), pady=px(2))
            cb = ttk.Combobox(body, state="readonly", width=18, font=(FONT, 10), values=[p[1] for p in PAD_BUTTONS])
            cb.grid(row=2 + i, column=2, sticky="w", pady=px(2))
            cb.bind("<<ComboboxSelected>>", lambda e, i=i: pad_pick(i))
            kbtn.append(kb)
            pcb.append(cb)
        dlg.bind("<KeyPress>", on_key)
        n = 2 + len(BINDINGS)
        msg.grid(row=n, column=0, columnspan=3, sticky="w", pady=(px(8), 0))
        foot = ttk.Frame(body)
        foot.grid(row=n + 1, column=0, columnspan=3, sticky="ew", pady=(px(12), 0))

        def defaults():
            keys[:] = [b[2] for b in BINDINGS]
            pads[:] = [b[3] for b in BINDINGS]
            waiting[0] = None
            show()

        def save():
            try:
                for i, b in enumerate(BINDINGS):
                    ini_set(ini, "bindings", "key_" + b[1], keys[i])
                    ini_set(ini, "bindings", "pad_" + b[1], pads[i])
            except OSError as e:
                messagebox.showerror(APP, str(e), parent=dlg)
                return
            dlg.destroy()
            say_saved("Control bindings saved.")

        ttk.Button(foot, text="Save", command=save, style="Go.TButton").pack(side="right")
        ttk.Button(foot, text="Cancel", command=dlg.destroy).pack(side="right", padx=px(8))
        ttk.Button(foot, text="Reset to defaults", command=defaults, style="Quiet.TButton").pack(side="left")
        show()
        dialog_show(dlg, dlg)

    def ra_dialog():
        ini = ini_file()
        if not ini:
            messagebox.showinfo(APP, "Install the game first.")
            return
        dlg, body = dialog("RetroAchievements", (
            "Earn the RetroAchievements set for Rugrats: Search for Reptar while you play. RetroAchievements allows "
            "PC ports like this one in casual (softcore) mode only, so unlocks count as casual. You need a free "
            "account from retroachievements.org.\n\nYour password is sent only to RetroAchievements and is not "
            "saved: the game keeps a login token in retroachievements.json.\n\n" + RA_CREDIT + "."), 460)
        body.columnconfigure(1, weight=1)
        state_lbl = ttk.Label(body, style="Head.TLabel", text="")
        state_lbl.grid(row=1, column=0, columnspan=2, sticky="w", pady=(0, px(8)))
        user_var, pass_var = tk.StringVar(), tk.StringVar()
        on_var = tk.IntVar()
        ttk.Label(body, text="User name").grid(row=2, column=0, sticky="w", padx=(0, px(16)), pady=px(4))
        user_ent = ttk.Entry(body, textvariable=user_var, width=32, font=(FONT, 10))
        user_ent.grid(row=2, column=1, sticky="ew", pady=px(4))
        ttk.Label(body, text="Password").grid(row=3, column=0, sticky="w", padx=(0, px(16)), pady=px(4))
        pass_ent = ttk.Entry(body, textvariable=pass_var, width=32, show="•", font=(FONT, 10))
        pass_ent.grid(row=3, column=1, sticky="ew", pady=px(4))
        on_chk = ttk.Checkbutton(body, text="  Earn achievements while playing", variable=on_var)
        on_chk.grid(row=4, column=0, columnspan=2, sticky="w", pady=(px(10), 0))
        msg = ttk.Label(body, style="Ok.TLabel", text="", wraplength=px(460), justify="left")
        msg.grid(row=5, column=0, columnspan=2, sticky="w", pady=(px(8), 0))
        foot = ttk.Frame(body)
        foot.grid(row=6, column=0, columnspan=2, sticky="ew", pady=(px(12), 0))
        login_btn = ttk.Button(foot, text="Log in", style="Go.TButton")
        logout_btn = ttk.Button(foot, text="Log out", style="Quiet.TButton")
        sending = {"on": False}

        def show():
            user, logged, enabled = ra_state(ini)
            state_lbl.config(text=f"Logged in as {user}" if logged else "Not logged in")
            if user and not user_var.get():
                user_var.set(user)
            on_var.set(1 if enabled and logged else 0)
            on_chk.config(state="normal" if logged else "disabled")
            logout_btn.config(state="normal" if logged else "disabled")
            login_btn.config(state="disabled" if sending["on"] else "normal")
            ra_line()

        def toggle():
            try:
                ini_set(ini, RA_SEC, "enabled", on_var.get())
            except OSError as e:
                messagebox.showerror(APP, str(e), parent=dlg)
            msg.config(text="Achievements on." if on_var.get() else "Achievements off (you stay logged in).")
            ra_line()

        def finish(res):
            sending["on"] = False
            if isinstance(res, Exception):
                text = str(res)
            else:
                try:
                    ra_save_login(ini, *res)
                    text = f"Logged in as {res[0]}. Achievements are on; the game connects when it starts."
                except OSError as e:
                    text = str(e)
            if dlg.winfo_exists():   # closed meanwhile: the login still counts
                msg.config(text=text)
                show()
            else:
                ra_line()

        def do_login(e=None):
            u, pw = user_var.get().strip(), pass_var.get()
            if sending["on"]:
                return
            if not u or not pw:
                msg.config(text="Enter your RetroAchievements user name and password.")
                return
            sending["on"] = True
            pass_var.set("")
            msg.config(text="Logging in...")
            show()

            def work():
                try:
                    res = ra_login(u, pw)
                except RuntimeError as ex:
                    res = ex
                root.after(0, lambda: finish(res))
            threading.Thread(target=work, daemon=True).start()

        def do_logout():
            try:
                ra_logout(ini)
            except OSError as e:
                messagebox.showerror(APP, str(e), parent=dlg)
                return
            msg.config(text="Logged out. The login token was removed.")
            show()

        on_chk.config(command=toggle)
        login_btn.config(command=do_login)
        logout_btn.config(command=do_logout)
        pass_ent.bind("<Return>", do_login)
        login_btn.pack(side="right")
        ttk.Button(foot, text="Close", command=dlg.destroy).pack(side="right", padx=px(8))
        logout_btn.pack(side="left")
        show()
        dialog_show(dlg, pass_ent if user_var.get() else user_ent)
        t = os.environ.get("RUGRATS_LAUNCHER_RA_TEST")   # testing: "<user>:<password>" fills the form and logs in
        if t and ":" in t:
            user_var.set(t.split(":", 1)[0])
            pass_var.set(t.split(":", 1)[1])
            dlg.after(300, do_login)

    input_page = pages["Game/Input"]

    def make_binds(page):
        f = ttk.Frame(page)
        b = ttk.Button(f, text="Change...", command=bindings_dialog)
        b.pack(side="left")
        return f, b
    add_row(input_page, "Control bindings", make_binds,
            "Choose the keyboard key and controller button for each PS1 button.")
    ra_lbl = []

    def make_ra(page):
        f = ttk.Frame(page)
        b = ttk.Button(f, text="Account...", command=ra_dialog)
        b.pack(side="left")
        ra_lbl.append(ui.label(f, "", "Muted.TLabel"))
        ra_lbl[0].pack(side="left", padx=px(12))
        return f, b
    add_row(input_page, "RetroAchievements", make_ra,
            "Log in to RetroAchievements to earn achievements while you play (casual mode).")

    def ra_line():
        user, logged, enabled = ra_state(ini_file())
        ra_lbl[0].config(text=(f"{user}, " + ("on" if enabled else "off")) if logged else "Not logged in")

    text_rows = []  # (row, StringVar)
    for srow in TEXT_SETTINGS:
        def make_text(page, srow=srow):
            f, var = ttk.Frame(page), tk.StringVar()
            ent = ttk.Entry(f, textvariable=var, width=26, font=(FONT, 10))
            ent.pack()
            text_rows.append((srow, var))
            return f, ent
        add_row(pages[srow[0]], srow[1], make_text, srow[5])
    for p in pages.values():   # room under the last row
        ttk.Frame(p, height=px(16)).grid(row=p.grid_size()[1], column=0)

    set_msg = ui.label(sbar, style="Ok.TLabel")
    set_msg.pack(side="left")

    def settings_dirty():
        """Shows how many settings differ from the saved ones; returns that number (0 when nothing is installed)"""
        n = sum(s.get() != b for s, b in zip(rows, base))
        ok = bool(ini_file())
        undo_btn.config(state="normal" if n or text_rows else "disabled")
        save_btn.config(state="normal" if ok and (n or text_rows) else "disabled")
        set_msg.config(text="Install the game first." if not ok else
                       "" if not n else "1 change not saved" if n == 1 else f"{n} changes not saved")
        return n if ok else 0

    def say_saved(text):
        set_msg.config(text=text)
        root.after(2500, settings_dirty)

    def settings_load():
        ini = ini_file()
        base[:] = [ini_int(ini, r[2], r[3], r[4]) if ini else r[4] for r in SETTINGS]
        for s, v in zip(rows, base):
            s.set(v)
        for srow, var in text_rows:
            var.set(ini_str(ini, srow[2], srow[3]) if ini else "")
        ra_line()
        settings_dirty()

    def settings_defaults():
        for s in rows:
            s.set(s.row[4])
        for srow, var in text_rows:
            var.set("")
        settings_dirty()

    def settings_save():
        """True when everything is in rugrats.ini"""
        ini = ini_file()
        if not ini:
            return False
        for srow, var in text_rows:
            v = var.get().strip()
            if v and not re.fullmatch(srow[4], v):
                messagebox.showerror(APP, f"{srow[1]}: '{v}' is not valid. {srow[5]}")
                return False
        try:
            for srow, var in text_rows:
                v = var.get().strip()
                if v != ini_str(ini, srow[2], srow[3]):
                    ini_set(ini, srow[2], srow[3], v)
            for s in rows:
                srow, v = s.row, s.get()
                if ini_has(ini, srow[2], srow[3]) or v != srow[4]:
                    if ini_int(ini, srow[2], srow[3], srow[4]) != v or not ini_has(ini, srow[2], srow[3]):
                        ini_set(ini, srow[2], srow[3], v)
        except OSError as e:
            messagebox.showerror(APP, str(e))
            return False
        base[:] = [s.get() for s in rows]
        settings_dirty()
        say_saved("Saved.")
        return True

    def settings_ask(before):
        """Changed settings that are not saved: save them, drop them or stay. False = stay."""
        if not settings_dirty():
            return True
        ans = messagebox.askyesnocancel(APP, f"You changed settings and did not save them.\n\nSave them before {before}?")
        if ans:
            return settings_save()
        return ans is not None

    save_btn = ttk.Button(sbar, text="Save", command=settings_save, style="Go.TButton")
    save_btn.pack(side="right")
    undo_btn = ttk.Button(sbar, text="Undo changes", command=settings_load)
    undo_btn.pack(side="right", padx=px(8))
    ttk.Button(sbar, text="Defaults", command=settings_defaults, style="Quiet.TButton").pack(side="right")

    # -- Mods page: list in load order (later wins), on/off, add / remove. Saved to rugrats.ini right away.
    ui.label(mod_tab, (
        "Mods change the game: cheats, memory patches, replaced game files and texture packs. Turn one on with its switch, "
        "a double-click or Space; mods lower in the list win over the ones above. Changes to mods with files apply at the "
        "next game start. In game: F1 > Game/Input > Mods."), "Muted.TLabel", wrap=True).pack(fill="x", pady=(px(18), px(10)))
    hdf = ttk.Frame(mod_tab)   # packed from the bottom up: the list gets what is left
    hdf.pack(side="bottom", fill="x", pady=(0, px(16)))
    ui.line(mod_tab).pack(side="bottom", fill="x", pady=px(14))
    mod_info = ui.label(mod_tab, style="Muted.TLabel", wrap=True)
    mod_info.pack(side="bottom", fill="x", pady=(px(2), 0))
    mod_name = ui.label(mod_tab, wrap=True)
    mod_name.pack(side="bottom", fill="x", pady=(px(12), 0))
    mbar = ttk.Frame(mod_tab)
    mbar.pack(side="bottom", fill="x", pady=(px(10), 0))
    mod_warn = ui.label(mod_tab, style="Bad.TLabel", wrap=True)
    mbox = ttk.Frame(mod_tab)
    mbox.pack(fill="both", expand=True)
    tree = ttk.Treeview(mbox, columns=("name", "ver", "author", "what"), show="tree headings", selectmode="browse", height=3)
    tree.column("#0", width=px(64), stretch=False, anchor="w")
    for col, txt, w, st in (("name", "Mod", 220, True), ("ver", "Version", 70, False),
                            ("author", "Author", 150, True), ("what", "Contents", 190, True)):
        tree.heading(col, text=txt, anchor="w")
        tree.column(col, width=px(w), stretch=st, anchor="w")
    tree.tag_configure("off", foreground=C["muted"])
    tree.tag_configure("bad", foreground=C["bad"])
    msb = ttk.Scrollbar(mbox, orient="vertical", command=tree.yview)

    def tree_bar(a, b):   # the bar shows only when the list is longer than its place
        if float(a) > 0 or float(b) < 1:
            msb.pack(side="right", fill="y", before=tree)
        else:
            msb.pack_forget()
        msb.set(a, b)
    tree.pack(side="left", fill="both", expand=True)
    tree.config(yscrollcommand=tree_bar)
    mstate = {"list": []}

    def mods_refresh(keep=None):
        d = installed_dir()
        tree.delete(*tree.get_children())
        mstate["list"] = list_mods(d) if d else []
        for m in mstate["list"]:
            tree.insert("", "end", iid=m["id"], tags=("bad" if m["error"] else "on" if m["on"] else "off",),
                        text="Error" if m["error"] else "", image="" if m["error"] else ui.switch(m["on"]),
                        values=(m["name"] or m["id"], m["version"], m["author"], mod_summary(m)))
        if not (keep and tree.exists(keep)):
            keep = mstate["list"][0]["id"] if mstate["list"] else None
        if keep:
            tree.selection_set(keep)
            tree.focus(keep)   # the arrow keys go on from here
            tree.see(keep)
        warn = "\n".join(mod_conflicts(mstate["list"]))
        mod_warn.config(text=warn)
        if warn:
            mod_warn.pack(side="bottom", fill="x", pady=(px(8), 0), after=mbar)
        else:
            mod_warn.pack_forget()
        mods_select()

    def mods_cur():
        sel = tree.selection()
        return next((m for m in mstate["list"] if m["id"] == sel[0]), None) if sel else None

    def mods_select(e=None):
        d, m = installed_dir(), mods_cur()
        if m:
            mod_name.config(text=f"{m['name'] or m['id']} {m['version']}".strip() + (f"  by {m['author']}" if m["author"] else ""))
            mod_info.config(text=("Not loaded: " + m["error"]) if m["error"] else m["description"])
        else:
            mod_name.config(text="No mods installed" if d else "The game is not installed")
            mod_info.config(text="Add one from a .zip or a folder." if d else "Install it on the Play page first.")
        lst = mstate["list"]
        i = lst.index(m) if m else -1
        on_btn.config(text="Turn off" if m and m["on"] else "Turn on", state="normal" if m else "disabled")
        up_btn.config(state="normal" if m and m["on"] and i > 0 else "disabled")
        down_btn.config(state="normal" if m and m["on"] and i + 1 < len(lst) and lst[i + 1]["on"] else "disabled")
        rem_btn.config(state="normal" if m else "disabled")
        for b in (zip_btn, dir_btn, open_btn):
            b.config(state="normal" if d else "disabled")

    def mods_save(keep):
        ini = ini_file()
        try:
            mods_set_enabled(ini, [m["id"] for m in mstate["list"] if m["on"]])
        except OSError as e:
            messagebox.showerror(APP, str(e))
        mods_refresh(keep)

    def mods_toggle(e=None):
        m = mods_cur()
        if not m:
            return
        if m["error"]:
            messagebox.showerror(APP, f"{m['id']} can't be turned on:\n{m['error']}")
            return
        m["on"] = not m["on"]
        mstate["list"].remove(m)  # on: last of the enabled ones (end of the load order); off: back among the rest
        mstate["list"].insert(sum(1 for x in mstate["list"] if x["on"]), m)
        mods_save(m["id"])

    def mods_click(e, double=False):
        """A click on a row's switch flips it, a double-click anywhere on the row too"""
        r = tree.identify_row(e.y)
        if not r or not (double or tree.identify_column(e.x) == "#0"):
            return None
        tree.selection_set(r)
        tree.focus_set()
        mods_toggle()
        return "break"

    def mods_move(dirn):
        m = mods_cur()
        if not m or not m["on"]:
            return
        lst = mstate["list"]
        i = lst.index(m)
        j = i + dirn
        if 0 <= j < len(lst) and lst[j]["on"]:
            lst[i], lst[j] = lst[j], lst[i]
            mods_save(m["id"])

    def mods_add(folder):
        d = installed_dir()
        if not d:
            return
        src = filedialog.askdirectory(title="Mod folder (with mod.ini)") if folder else filedialog.askopenfilename(
            title="Mod", filetypes=[("Mod (.zip)", "*.zip"), ("All files", "*.*")])
        if not src:
            return
        src = os.path.normpath(src)
        try:
            try:
                m = add_mod(src, d)
            except ModError as e:
                if "already installed" not in str(e) or not messagebox.askyesno(APP, f"{e}.\n\nReplace it?"):
                    raise
                m = add_mod(src, d, replace=True)
        except (ModError, OSError) as e:
            messagebox.showerror(APP, f"Can't add the mod:\n{e}")
            return
        mods_refresh(m["id"])
        if m["error"]:
            messagebox.showwarning(APP, f"Added '{m['id']}', but the game will not load it:\n{m['error']}")

    def mods_remove():
        m, d = mods_cur(), installed_dir()
        if not m or not d:
            return
        if not messagebox.askyesno(APP, f"Delete the mod '{m['name'] or m['id']}'?\n\n{m['path']}\n\n"
                                        "This deletes its folder and can't be undone.", icon="warning", default="no"):
            return
        try:
            remove_mod(d, m["id"])
        except (ModError, OSError) as e:
            messagebox.showerror(APP, str(e))
        mods_refresh()

    def mods_open():
        d = installed_dir()
        if d:
            os.makedirs(mods_folder(d), exist_ok=True)
            os.startfile(mods_folder(d))

    on_btn = ttk.Button(mbar, text="Turn on", command=mods_toggle, width=8)
    up_btn = ttk.Button(mbar, text="Move up", command=lambda: mods_move(-1))
    down_btn = ttk.Button(mbar, text="Move down", command=lambda: mods_move(+1))
    rem_btn = ttk.Button(mbar, text="Remove...", command=mods_remove, style="Quiet.TButton")
    zip_btn = ttk.Button(mbar, text="Add .zip...", command=lambda: mods_add(False))
    dir_btn = ttk.Button(mbar, text="Add folder...", command=lambda: mods_add(True))
    open_btn = ttk.Button(mbar, text="Open folder", command=mods_open, style="Quiet.TButton")
    for b in (on_btn, up_btn, down_btn, rem_btn):   # the selected mod
        b.pack(side="left", padx=(0, px(6)))
    for b in (dir_btn, zip_btn, open_btn):          # the whole list
        b.pack(side="right", padx=(px(6), 0))
    tree.bind("<<TreeviewSelect>>", mods_select)
    tree.bind("<Button-1>", mods_click)
    tree.bind("<Double-1>", lambda e: mods_click(e, True))
    tree.bind("<space>", mods_toggle)

    # -- HD textures: a texture pack made from the player's own disc, quick (no AI) or with an AI model they pick
    ui.label(hdf, "HD textures", "Head.TLabel").pack(anchor="w")
    ui.label(hdf, (
        "Every texture of the game at 4 times the detail, made from your own disc. Quick: ready in under a minute, "
        "nothing to download. With AI: sharper, with an upscaling model you pick; downloads PyTorch once and takes "
        "longer. Either one is added to the list above and switched on (GPU renderer). Textures you dumped "
        "(Settings > Game/Input > Dump textures) are included too."), "Muted.TLabel", wrap=True).pack(fill="x", pady=(px(4), px(10)))
    hrow = ttk.Frame(hdf)
    hrow.pack(fill="x")
    hd_quick_btn = ttk.Button(hrow, text="Make HD textures (quick)")
    hd_ai_btn = ttk.Button(hrow, text="Make HD textures with AI...")
    hd_stop_btn = ttk.Button(hrow, text="Stop")
    for b in (hd_quick_btn, hd_ai_btn):
        b.pack(side="left", padx=(0, px(8)))
    hd_msg = ui.label(hrow, "", "Muted.TLabel", wrap=True)
    hd_msg.pack(side="left", fill="x", expand=True, padx=(px(8), 0))
    hd_bar = ttk.Progressbar(hdf, maximum=1.0)
    hd = {"on": False, "proc": {}}

    def hd_state():
        d = installed_dir()
        for b in (hd_quick_btn, hd_ai_btn):
            b.config(state="normal" if d and not hd["on"] else "disabled")
        if hd["on"]:   # Stop and the bar are there only while something runs
            hd_stop_btn.pack(side="left", padx=(0, px(8)), before=hd_msg)
            hd_bar.pack(fill="x", pady=(px(12), 0))
        else:
            hd_stop_btn.pack_forget()
            hd_bar.pack_forget()
        if d and not hd["on"]:
            have = [f"{name}: {n} textures" for name, mid_ in (("quick", HD_QUICK), ("AI", HD_AI))
                    if (n := hd_count(d, mid_))]
            hd_msg.config(text=("Made so far: " + ", ".join(have)) if have else "")

    def hd_start(job, first=""):
        d = installed_dir()
        if not d or hd["on"]:
            return
        hd["on"], hd["proc"] = True, {}
        hd_bar.config(value=0)
        hd_msg.config(text=first)
        hd_state()

        def work():
            try:
                job(d, lambda s: q.put(("hd_log", s)), lambda f: q.put(("hd_bar", f)), hd["proc"])
                q.put(("hd_done", None))
            except HdStop:
                q.put(("hd_stopped", None))
            except InstallError as e:
                q.put(("hd_fail", str(e)))
            except Exception as e:  # show anything unexpected instead of dying silently
                q.put(("hd_fail", f"{type(e).__name__}: {e}"))
        threading.Thread(target=work, daemon=True).start()

    def hd_quick():
        cc = cc_var.get().strip()
        hd_start(lambda d, log, prog, proc: hd_make_quick(d, cc, log, prog, proc), "Reading your disc...")

    def hd_pick_models():
        c = cfg_load()
        messagebox.showinfo(APP, (
            "Pick a 4x upscaling model file (.pth or .safetensors).\n\n"
            "Models are not included. Get one yourself, for example from openmodeldb.info: on this game "
            "4xTextureDAT2_otf gave the cleanest lines; 4x-UltraSharpV2 is a good second model for speckled "
            "spots like carpet and grass. Check the model's licence before you use it."))
        types = [("Upscaling model", "*.pth *.safetensors *.pt *.ckpt"), ("All files", "*.*")]
        start = os.path.dirname(c.get("hd_model", "")) or None
        model = filedialog.askopenfilename(title="4x upscaling model", filetypes=types, initialdir=start)
        if not model:
            return None
        grain = ""
        if messagebox.askyesno(APP, "Also pick a second model for speckled spots (carpet, grass)?\n\n"
                                    "Optional. Without one the first model does everything.", default="no"):
            grain = filedialog.askopenfilename(title="Second 4x model (speckled spots)", filetypes=types,
                                               initialdir=os.path.dirname(model)) or ""
        c["hd_model"], c["hd_grain"] = os.path.normpath(model), os.path.normpath(grain) if grain else ""
        cfg_save(c)
        return c["hd_model"], c["hd_grain"]

    def hd_ai():
        d = installed_dir()
        if not d or hd["on"]:
            return
        if not hd_ai_ready(d):
            hd_msg.config(text="Looking for your graphics card...")
            root.update_idletasks()
            try:
                index, what = hd_ai_plan()
            except Exception as e:
                hd_msg.config(text="")
                messagebox.showerror(APP, f"Can't reach the download servers:\n{e}")
                return
            free = shutil.disk_usage(d).free
            need = 8 << 30 if index else 2 << 30
            if free < need:
                hd_msg.config(text="")
                messagebox.showerror(APP, f"Not enough free space on the disk with the game: {need >> 30} GB needed, "
                                          f"{free / (1 << 30):.1f} GB free.")
                return
            if not messagebox.askyesno(APP, (
                    "Making textures with AI needs PyTorch and a few helpers (spandrel, NumPy, Pillow). The launcher "
                    "downloads them once from pypi.org and download.pytorch.org into\n\n"
                    f"{os.path.join(d, HD_TOOLS)}\n\n{what}.\n\nNothing else on your computer is changed; "
                    "uninstalling the game removes them. Download now?")):
                hd_msg.config(text="")
                return
            models = hd_pick_models()
            if not models:
                hd_msg.config(text="")
                return

            def job(d, log, prog, proc):
                hd_ai_setup(d, index, log, lambda f: prog(f * 0.2), proc)
                hd_make_ai(d, *models, log, lambda f: prog(0.2 + f * 0.8), proc)
            hd_start(job, "Downloading PyTorch...")
            return
        c = cfg_load()
        models = None
        if c.get("hd_model") and os.path.isfile(c["hd_model"]):
            ans = messagebox.askyesnocancel(APP, f"Use the same model as last time?\n\n{c['hd_model']}"
                                                 + (f"\n{c['hd_grain']}" if c.get("hd_grain") else "")
                                                 + "\n\nNo: pick another one.")
            if ans is None:
                return
            if ans:
                models = c["hd_model"], c.get("hd_grain", "") if os.path.isfile(c.get("hd_grain", "") or "") else ""
        models = models or hd_pick_models()
        if models:
            if hd_count(d, HD_AI) and messagebox.askyesno(APP, (
                    "An AI pack was made before. Keep its pictures and only make the missing ones?\n\n"
                    "No: make every picture again (needed after picking a different model).")) is False:
                shutil.rmtree(os.path.join(hd_folder(d, HD_AI), "textures"), ignore_errors=True)
            hd_start(lambda d, log, prog, proc: hd_make_ai(d, *models, log, prog, proc), "Starting the AI...")

    def hd_stop():
        hd["proc"]["stop"] = True
        p = hd["proc"].get("p")
        if p:
            try:
                p.kill()
            except OSError:
                pass

    hd_quick_btn.config(command=hd_quick)
    hd_ai_btn.config(command=hd_ai)
    hd_stop_btn.config(command=hd_stop)

    # -- shared
    def refresh():
        d = installed_dir()
        ok = bool(d)
        if ok:
            exe, disc = os.path.join(d, "Rugrats.exe"), ini_str(os.path.join(d, "rugrats.ini"), "game", "disc")
            found = os.path.isfile(disc)
            region = built_for(exe)
            for w in (fact_name["Game version"], fact["Game version"]):   # a build from before the regions has no name
                (w.grid if region else w.grid_remove)()
            fact["Game version"].config(text=region.name if region else "")
            fact["Disc image"].config(text=disc if found else (disc or "None") + "  (not found)",
                                      style="TLabel" if found else "Bad.TLabel")
            fact["Installed in"].config(text=d)
            if found:
                status.config(text="Ready to play")
                status2.config(text="The launcher comes back when you quit the game.")
                if not disc_var.get():
                    disc_var.set(disc)
            else:
                status.config(text="The disc image is missing")
                status2.config(text="It was moved or deleted. Play will ask you where it is now.")
        else:
            status.config(text="Not installed yet")
            status2.config(text="Pick your own disc image of the game below, then press Install.")
        for w in (facts, acts, tos_row, inst_head, inst_title, fold_btn, bar):
            w.pack_forget()
        prev = top   # what the page shows, in order
        for w, gap, show in ((facts, 22, ok), (acts, 18, ok), (tos_row, 10, ok and tos_btns), (inst_head, 26, True)):
            if show:
                w.pack(fill="x", pady=(px(gap), 0), after=prev)
                prev = w
        (fold_btn if ok else inst_title).pack(side="left")
        fold_set(True if not ok else bool(fold["open"]) if fold["was"] else False)
        fold["was"] = ok
        play_btn.config(text="Play" if ok else "Install", state="normal")
        for b in [folder_btn, lnk_btn, steam_btn, unin_btn] + tos_btns:
            b.config(state="normal" if ok else "disabled")
        inst_btn.config(state="normal")
        (inst_btn.grid if ok else inst_btn.grid_remove)()   # not installed: the big button is Install
        settings_load()
        mods_refresh()
        hd_state()

    def relocate_disc(ini):
        """Disc path in the ini is dead: ask for the image again and check it."""
        p = filedialog.askopenfilename(title="The disc image has moved. Where is it now?",
                                       filetypes=[("PS1 disc image", "*.bin *.cue"), ("All files", "*.*")])
        if not p:
            return False
        try:
            p = resolve_disc(p)
            if is_chd(p):
                raise InstallError("Pick the .bin or .cue here. To use a .chd, use it in "
                                   "Install / update: it is unpacked into the install folder.")
            root.config(cursor="watch")
            root.update()
            region, built = verify_disc(p), built_for(os.path.join(installed_dir(), "Rugrats.exe"))
            if built and region is not built:
                raise InstallError(f"This is the {region.name} disc, and the installed game was built from the "
                                   f"{built.name} one.\n\nTo change the game's language, pick this disc in "
                                   "Install / update.")
        except InstallError as e:
            messagebox.showerror(APP, str(e))
            return False
        finally:
            root.config(cursor="")
        try:
            ini_set(ini, "game", "disc", disc_for_ini(p))
        except (InstallError, OSError) as e:
            messagebox.showerror(APP, str(e))
            return False
        return True

    def add_shortcut():
        d = installed_dir()
        if not d:
            return
        dflt = shortcut_path()
        p = filedialog.asksaveasfilename(
            title="Where should the shortcut go?", initialdir=os.path.dirname(dflt),
            initialfile=os.path.basename(dflt), defaultextension=".lnk", filetypes=[("Shortcut", "*.lnk")])
        if not p:
            return
        try:
            lnk = make_shortcut(d, p)
        except InstallError as e:
            messagebox.showerror(APP, str(e))
            return
        messagebox.showinfo(APP, f"Shortcut made:\n{lnk}\n\nIt starts the game directly (no launcher).")

    def add_steam():
        d = installed_dir()
        if busy["on"] or not d:
            return
        try:
            steam_config_dir()
        except InstallError as e:
            messagebox.showerror(APP, str(e))
            return
        restart = steam_running()
        if restart:
            if not messagebox.askokcancel(
                    APP, "Steam is running. It only reads its list of non-Steam games when it starts, and would "
                         "undo the change when it closes.\n\nOK = close Steam, add the game, then start Steam again\n"
                         "Cancel = do nothing", icon="warning"):
                return
            exe = os.path.join(steam_dir(), "steam.exe")
            root.config(cursor="watch")
            try:
                subprocess.Popen([exe, "-shutdown"])
                for _ in range(600):  # up to 60 s
                    root.update()
                    root.after(100)
                    if not steam_running():
                        break
                else:
                    messagebox.showerror(APP, "Steam didn't close. Close it yourself (Steam menu > Exit), "
                                              "then press Add to Steam again.")
                    return
                root.after(1500)  # let it finish writing its files
            except OSError as e:
                messagebox.showerror(APP, f"Can't close Steam: {e}")
                return
            finally:
                root.config(cursor="")
        try:
            vdf, how = add_to_steam(d)
        except InstallError as e:
            messagebox.showerror(APP, str(e))
            return
        finally:
            if restart:
                try:
                    subprocess.Popen([os.path.join(steam_dir(), "steam.exe")])
                except OSError:
                    pass
        log(f"Steam: {how} '{STEAM_NAME}' in {vdf}")
        messagebox.showinfo(APP, f"'{STEAM_NAME}' {how} in your Steam library (non-Steam games)."
                                 + ("" if restart else "\n\nIt shows up the next time Steam starts."))

    def do_uninstall():
        d = installed_dir()
        if busy["on"] or not d:
            return
        keep = messagebox.askyesnocancel(
            APP, f"Uninstall the game from\n{d} ?\n\nYour disc image is not touched "
                 "(only a copy made by the installer is removed).\n\n"
                 "Yes = uninstall, keep my settings and saves\n"
                 "No = uninstall and DELETE my settings and saves too\n"
                 "Cancel = do nothing", icon="warning", default="cancel")
        if keep is None:
            return
        if not keep and not messagebox.askyesno(
                APP, f"Delete rugrats.ini and every save in\n{os.path.join(d, 'saves')} ?\n\nThis can't be undone.",
                icon="warning", default="no"):
            return
        try:
            uninstall(d, purge=not keep, log=log)
        except InstallError as e:
            messagebox.showerror(APP, str(e))
        refresh()

    lnk_btn.config(command=add_shortcut)
    steam_btn.config(command=add_steam)
    unin_btn.config(command=do_uninstall)

    def play():
        d = installed_dir()
        if busy["on"]:
            return
        if not d:
            start_install()
            return
        if not settings_ask("playing"):
            return
        ini = os.path.join(d, "rugrats.ini")
        if not os.path.isfile(ini_str(ini, "game", "disc")) and not relocate_disc(ini):
            refresh()
            return
        try:
            proc = subprocess.Popen([os.path.join(d, "Rugrats.exe")], cwd=d)
        except OSError as e:
            messagebox.showerror(APP, f"Can't start the game: {e}")
            return
        busy["on"] = True
        working("The game is running", "The launcher comes back when you quit it.")
        root.iconify()

        def wait():
            proc.wait()
            q.put(("game_over", None))
        threading.Thread(target=wait, daemon=True).start()

    play_btn.config(command=play)

    def play_templeos():
        d = installed_dir()
        if busy["on"] or not d:
            return
        if not tos_play.find_vmrun():
            if messagebox.askyesno(APP, "The TempleOS version runs in VMware Workstation Pro, which is not installed. It is free.\n\n"
                                        "Open its download page?"):
                import webbrowser
                webbrowser.open(tos_play.VMWARE_URL)
            return
        if not tos_built(d) and not messagebox.askokcancel(
                APP, "This builds the game for TempleOS, a small 16-colour operating system, and starts it in a VMware window. "
                     "It is an experiment: expect rough edges.\n\nIt needs about 2 GB of disk space and downloads TempleOS (17 MB) "
                     "from templeos.org.\n\nThe commands are typed for you: leave the keyboard and mouse alone until the game shows up."):
            return
        busy["on"] = True
        working("Starting the TempleOS version", "The first time it is built from your disc. The steps show below.")
        cc = cc_var.get().strip()

        def work():
            try:
                tos_play_game(d, cc, log=lambda s: q.put(("log", s)))
                q.put(("tos_on", None))
            except InstallError as e:
                q.put(("fail", str(e)))
            except Exception as e:
                q.put(("fail", f"{type(e).__name__}: {e}"))
        threading.Thread(target=work, daemon=True).start()

    for b in tos_btns:
        b.config(command=play_templeos)

    def pump():
        try:
            while True:
                kind, val = q.get_nowait()
                if kind == "log":
                    log(val)
                elif kind == "bar":
                    bar.config(value=val)
                elif kind == "done":
                    busy["on"] = False
                    fold["open"] = False   # installed: fold the options away again
                    refresh()
                    show_page("Play")
                    hooks["show"]()
                    messagebox.showinfo(APP, "Installed. Press Play to start the game.")
                elif kind == "fail":
                    busy["on"] = False
                    log("FAILED: " + val)
                    refresh()
                    messagebox.showerror(APP, val)
                elif kind == "hd_log":
                    hd_msg.config(text=val.strip())
                elif kind == "hd_bar":
                    hd_bar.config(value=val)
                elif kind in ("hd_done", "hd_stopped", "hd_fail"):
                    hd["on"] = False
                    mods_refresh()
                    hd_state()
                    if kind == "hd_done":
                        messagebox.showinfo(APP, "HD textures are ready and switched on. They show at the next game start.")
                    elif kind == "hd_stopped":
                        hd_msg.config(text="Stopped. The pictures made so far are kept: press the button again to go on.")
                    else:
                        messagebox.showerror(APP, val)
                elif kind == "tos_on":
                    busy["on"] = False
                    refresh()
                elif kind == "game_over":
                    busy["on"] = False
                    root.deiconify()
                    refresh()  # the game's F1 menu may have changed settings
        except queue.Empty:
            pass
        root.after(80, pump)

    def select(page, cat=None):
        show_page(list(tab_pages)[page])
        if cat is not None:
            show_cat(TABS[cat])
    hooks.update(select=select, ra=ra_dialog, leaving=lambda: settings_ask("closing"))
    show_page("Play")
    show_cat(TABS[0])
    refresh()
    pump()


def soon_page(ui, parent, hooks):
    """The page of a game that is not ready yet"""
    high, letters = wordmark("Coming soon!", 420, "#ffffff", C["accent"])
    ui.label(parent, image=ui.pic(420, high, *letters)).pack(expand=True)


# The games in the rail, in order. "page" fills a frame with everything that game needs (its own installer, settings and
# mods); it runs the first time the game is opened. "disc" is the colour of the game's mark. A new game = a new row.
GAMES = [{"id": "reptar", "name": "Search for Reptar", "disc": "#6fae45", "page": reptar_page},
         {"id": "studio", "name": "Studio Tour", "disc": "#d9822b", "page": soon_page}]


def gui():
    import tkinter as tk
    from tkinter import ttk

    try:
        ctypes.windll.shcore.SetProcessDpiAwareness(1)
    except (AttributeError, OSError):
        pass
    root = tk.Tk()
    root.withdraw()
    root.title(LAUNCHER)
    ui = Ui(root, tk, ttk)
    px = ui.px
    root.iconphoto(True, *ui.icons())
    sw, sh = root.winfo_screenwidth(), root.winfo_screenheight() - px(80)   # the taskbar and the title bar
    w, h = min(px(1160), sw), min(px(780), sh)
    root.minsize(min(px(1064), sw), min(px(640), sh))
    root.geometry(f"{w}x{h}+{(sw - w) // 2}+{max(0, (sh - h) // 2)}")

    rail = ttk.Frame(root, style="Rail.TFrame", width=px(236))
    rail.pack(side="left", fill="y")
    rail.pack_propagate(False)
    name, sub = LAUNCHER.split(": ")
    ui.label(rail, "", "Brand.TLabel", image=ui.pic(72, 72, *block(72))).pack(pady=(px(20), px(10)))
    for text, *look, gap in ((name, "#ffffff", C["accent"], 0), (sub, C["rail_text"], 2)):
        high, letters = wordmark(text, 196, *look)
        ui.label(rail, "", "Brand.TLabel", image=ui.pic(196, high, *letters)).pack(pady=(px(gap), 0))
    ui.label(rail, "Games", "Rail.TLabel").pack(anchor="w", padx=px(20), pady=(px(28), px(6)))
    glist = ttk.Frame(rail, style="Rail.TFrame")
    glist.pack(fill="x", padx=px(10))
    host = ttk.Frame(root)
    host.pack(side="left", fill="both", expand=True, padx=(px(28), px(16)), pady=(px(20), 0))
    host.columnconfigure(0, weight=1)
    host.rowconfigure(0, weight=1)
    frames, hooks = {}, {}

    def open_game(gid):
        game_var.set(gid)
        if gid not in frames:
            frames[gid], hooks[gid] = ttk.Frame(host), {"show": lambda: open_game(gid)}
            next(g for g in GAMES if g["id"] == gid)["page"](ui, frames[gid], hooks[gid])
        for i, f in frames.items():
            if i == gid:
                f.grid(row=0, column=0, sticky="nswe")
            else:
                f.grid_remove()
        c = cfg_load()
        soon = next(g for g in GAMES if g["id"] == gid)["page"] is soon_page
        if len(GAMES) > 1 and c.get("game") != gid and not soon:   # open on the same game next time
            cfg_save(dict(c, game=gid))
    game_var, btns = ui.tab_row(glist, "Game.TRadiobutton", [(g["id"], "  " + g["name"]) for g in GAMES], open_game,
                                side="top", gap=px(4), compound="left")
    for g, b in zip(GAMES, btns):
        b.config(image=ui.disc(g["disc"]))

    def close():
        if all(h["leaving"]() for h in hooks.values() if "leaving" in h):
            root.destroy()
    root.protocol("WM_DELETE_WINDOW", close)

    ids = [g["id"] for g in GAMES]
    last = cfg_load().get("game")
    open_game(last if last in ids else ids[0])
    now = hooks[game_var.get()]
    if os.environ.get("RUGRATS_LAUNCHER_RA_TEST") is not None:   # testing: open the RetroAchievements dialog
        root.after(600, now["ra"])
    tab = os.environ.get("RUGRATS_LAUNCHER_TAB")  # testing: open on a given tab (0 play, 1 settings, 2 mods, "1,3" = settings page 3)
    if tab:
        now["select"](*(int(t) for t in tab.split(",")[:2]))
    root.update_idletasks()
    dark_titlebar(root)
    root.deiconify()
    root.mainloop()


def main():
    if sys.argv[1:2] == ["--play"]:   # before argparse: the player's own launch options are passed on as they are
        sys.exit(play(sys.argv[2:]))
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--install", metavar="DISC", help="install without the window")
    ap.add_argument("--dir", help="install folder")
    ap.add_argument("--cc", default="", help="clang to use")
    ap.add_argument("--copy-disc", action="store_true")
    ap.add_argument("--uninstall", action="store_true", help="remove the installed game (keeps settings and saves)")
    ap.add_argument("--purge", action="store_true", help="with --uninstall: delete settings and saves too")
    ap.add_argument("--shortcut", action="store_true", help="make a desktop shortcut to the installed game")
    ap.add_argument("--shortcut-at", metavar="LNK", help="with --shortcut: put it here instead of the desktop")
    ap.add_argument("--steam", action="store_true", help="add the installed game to Steam (close Steam first)")
    if TOS_EDITION:
        ap.add_argument("--templeos", action="store_true", help="build (when needed) and start the TempleOS version in VMware")
    ap.add_argument("--check", action="store_true", help="compare the settings table with host_win32.c")
    ap.add_argument("--validate-mod", metavar="DIR", help="check a mod folder the way the game reads it")
    ap.add_argument("--list-mods", action="store_true", help="list the installed mods in load order")
    ap.add_argument("--add-mod", metavar="ZIP_OR_DIR", help="install a mod (add --replace to overwrite)")
    ap.add_argument("--replace", action="store_true")
    ap.add_argument("--hd-quick", action="store_true", help="make the quick HD texture pack (no AI) and switch it on")
    ap.add_argument("--hd-ai-setup", action="store_true", help="download PyTorch etc. into <game>/hdtools for --hd-ai")
    ap.add_argument("--hd-ai", metavar="MODEL", help="make the AI HD texture pack with this 4x model file, switch it on")
    ap.add_argument("--hd-grain", metavar="MODEL", default="", help="with --hd-ai: a second model for speckled spots")
    ap.add_argument("--ra-login", metavar="USER", help="log in to RetroAchievements (asks for the password)")
    ap.add_argument("--ra-logout", action="store_true", help="remove the RetroAchievements login token")
    ap.add_argument("--ra-status", action="store_true", help="show the RetroAchievements login")
    ap.add_argument("--prepare", action="store_true", help="RecompLauncher setup step: build into --dir, no window")
    ap.add_argument("--game", default="", help="with --prepare: the disc image (left out: rebuild from the kept copy)")
    a = ap.parse_args()
    if a.prepare:
        if not a.dir:
            sys.exit("--prepare needs --dir")
        sys.exit(prepare(a.game, a.dir))
    if a.check:
        sys.exit(0 if check_table() else 1)
    if a.validate_mod:
        m = parse_mod(a.validate_mod)
        check_mod_files(m, open_disc(a.dir or installed_dir()))
        print(f"{m['id']}: {m['name']} {m['version']} - {mod_summary(m)}")
        sys.exit(1 if m["error"] else 0)
    if a.list_mods or a.add_mod:
        d = a.dir or installed_dir()
        if not d:
            sys.exit("no installed game found")
        if a.add_mod:
            try:
                m = add_mod(a.add_mod, d, a.replace)
            except (ModError, OSError) as e:
                sys.exit(f"can't add the mod: {e}")
            print(f"added {m['id']}: {mod_summary(m)}")
        mods = list_mods(d)
        for m in mods:
            print(f"{'ON ' if m['on'] else 'off'} {m['id']:24} {m['version']:8} {mod_summary(m)}")
        for w in mod_conflicts(mods):
            print("warning:", w)
        return
    if a.hd_quick or a.hd_ai_setup or a.hd_ai:
        d = os.path.abspath(a.dir) if a.dir else installed_dir()
        if not d or not os.path.isfile(os.path.join(d, "Rugrats.exe")):
            sys.exit("no installed game found")
        say = lambda s: print(s, flush=True)   # noqa: E731
        try:
            if a.hd_quick:
                hd_make_quick(d, a.cc or cfg_load().get("cc", ""), say)
            if a.hd_ai_setup:
                index, what = hd_ai_plan()
                say("Downloading " + what)
                hd_ai_setup(d, index, say)
            if a.hd_ai:
                hd_make_ai(d, os.path.abspath(a.hd_ai), os.path.abspath(a.hd_grain) if a.hd_grain else "", say)
        except InstallError as e:
            sys.exit(str(e))
        return
    if a.ra_login or a.ra_logout or a.ra_status:
        d = a.dir or installed_dir()
        ini = os.path.join(d, "rugrats.ini") if d else ""
        if not ini or not os.path.exists(ini):
            sys.exit("no installed game found")
        if a.ra_login:
            import getpass
            pw = os.environ.get("RUGRATS_RA_PASSWORD") or getpass.getpass("RetroAchievements password: ")   # env: tests
            try:
                user, token = ra_login(a.ra_login, pw)
            except RuntimeError as e:
                sys.exit(f"login failed: {e}")
            ra_save_login(ini, user, token)
        elif a.ra_logout:
            ra_logout(ini)
        user, logged, enabled = ra_state(ini)
        print(f"RetroAchievements: {'logged in as ' + user if logged else 'not logged in'}, "
              f"achievements {'on' if enabled else 'off'}")
        return
    if TOS_EDITION and a.templeos:
        d = os.path.abspath(a.dir) if a.dir else installed_dir()
        if not d or not os.path.isfile(os.path.join(d, "Rugrats.exe")):
            sys.exit("no installed game found")
        try:
            tos_play_game(d, a.cc, log=lambda s: print(s, flush=True), gui=not os.environ.get("RUGRATS_TOS_NOGUI"))   # env: tests
        except InstallError as e:
            sys.exit(str(e))
        return
    if a.uninstall or a.shortcut or a.steam:
        d = a.dir or installed_dir()
        if not d or not os.path.isfile(os.path.join(d, "Rugrats.exe")):
            sys.exit("no installed game found")
        try:
            if a.steam:
                if steam_running():
                    sys.exit("Steam is running: close it first (it would undo the change)")
                vdf, how = add_to_steam(d)
                print(f"Steam: {how} in {vdf}")
            elif a.shortcut:
                print("Shortcut:", make_shortcut(d, a.shortcut_at))
            else:
                uninstall(d, a.purge)
        except InstallError as e:
            sys.exit(str(e))
        return
    if a.install:
        try:
            install(a.install, a.dir or cfg_load().get("install_dir") or default_install_dir(), a.cc, a.copy_disc)
        except InstallError as e:
            sys.exit(f"install failed: {e}")
        return
    try:
        gui()
    except Exception:  # under pythonw (Launcher.bat) there is no console to show a crash
        import traceback
        ctypes.windll.user32.MessageBoxW(None, traceback.format_exc()[-1500:], LAUNCHER + " - error", 0x10)
        raise


if __name__ == "__main__":
    main()
