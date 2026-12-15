# Pose Kit editor (`posekit.html`)

Pose and animate the game's characters, then play the result in the game. It also shows the whole level, so you
can look down on it from above and place characters by clicking. The editor is one HTML file: open it in
Chrome or Edge (double-click). It needs the internet once to load three.js; nothing else is installed.

## 1. Get a character export

The editor shows the characters of one level, taken from a save state of that level. For the backyard, use any
save in the house (the hub, db 1):

```bat
python -I recomp\tools\posekit.py "Rugrats - Test Build\saves\rugrats_slot1.state"
```

This takes a few seconds and writes `build\posekit\rugrats_slot1.json`. It lists where every character stood;
a save made where you want to put someone gives you that spot's coordinates (Tommy's position).

The export also holds the level as it was loaded in that save: every room, the furniture and other props, with
their textures. With the Hub World Enhancements option on, that includes the family room, garage and closet.

The export holds models and textures from your disc: keep it on your PC, never share or commit it.

Exports made before the level viewer existed have no level in them: make the export again.

## 2. Load it

**Load characters…** (or drop the file on the view) and pick the export. If you worked on a scene before, the
editor offers to bring it back.

## 3. Look around the level

The editor opens on an **aerial view**: the whole level seen from straight above.

- **Aerial view** goes back to it at any time. **Above actor** looks straight down on the selected actor.
- Left-drag orbits, right-drag pans, the wheel zooms.
- **Level** / **Props** show or hide the rooms and the furniture.
- **Cut above** hides everything higher than the height you set. The house has two floors: drag it until the
  upstairs disappears to see into the ground floor (kitchen, living room, stairs). It also takes off ceilings and
  tree tops that are in the way.
- **Back faces** also draws walls and ceilings from behind. The game never does, which is why walls you look at
  from outside the room are see-through: that is normal.

## 4. Add actors

Pick a character in *Actors in this scene* and press **Add**. A character the save parks off the map (the babies
and Angelica, when they aren't in the hub) is put on the floor in the middle of the view, so point the view at the
spot first. Each character exists once in the level, so each can be
added once (Tommy is the player and does nothing in the game). **Remove** takes the selected actor out.

*Selected actor* sets its name, spot (x, y, z) and turn (yaw, degrees). The numbers are the game's world coordinates:
y points **down**, so a smaller y is higher. Or press **Move actor** (G) and drag the arrows.

**Shift+click** the level to put the selected actor on that spot (floor, lawn, table top). With Auto key on, it
becomes a key, so you can move a character across the yard by Shift+clicking at different times.

## 5. Pose

- **Start from a game pose:** *Poses from the game's cutscenes* lists poses of that character from the intro and the
  other cutscenes. Pick one or step with ◀ ▶. The actor keeps its facing unless *also the facing direction* is
  ticked.
- **Pick a bone:** click a body part in the view, or a name in *Bones*. Grey rows are parts the game gives no bone
  number (they follow their parent and cannot be posed).
- **Turn it:** drag the rings (**Rotate bone**, R), or use the x / y / z sliders. Numbers can be typed. **Local axes**
  (L) switches the rings between the bone's own axes and the world's.
- **Pose tools:** *Reset bone* / *Reset pose* go back to the pose in the save state, *Build pose* is the model with
  no rotations (arms out), *Copy pose* / *Paste pose* work between actors with the same skeleton.

Bone names: 0 pelvis, 1-3 left thigh / shin / foot, 5-7 right, 9 chest, 10-12 left upper arm / forearm / hand, 13-15
right, 16 head, 20 / 21 Angelica's pigtails. Spike has his own names (hind and front legs, tail, neck).

## 6. Animate

The bar at the bottom is the clip. Diamonds are keys of the selected actor; each actor has its own keys.

- With **Auto key** on, every change is stored as a key at the current time. Turn it off to try things without
  storing them (they are lost when the time changes).
- Click the bar to move the time, then pose: the editor blends from key to key.
- Click a key to jump to it, drag it to retime it, **Delete key** (Del) removes it. **Set key** (K) stores the pose
  as it is now.
- **Key ease** applies to the selected key (how it moves to the next): Smooth, Linear, or Hold (no blending).
- **Length** is the clip length in seconds. **Playback**: Loop, Back and forth (forwards then backwards, no jump at
  the end), Once (stops on the last pose). The game plays it the same way. Moving an actor (position / yaw) can
  be keyed too.
- **Play** (Space) and **Speed** only affect the preview.

## 7. Save, and see it in the game

**Save as…** and save `posekit.pose.json` in the game's folder, next to `Rugrats.exe`. Tick **Live**: from then on
every change is written to that file and the running game picks it up within a second. **Save project** (Ctrl+S)
writes to the same file again; **Open project…** loads one back.

If the browser can't write files directly, the project goes to your downloads folder; copy it next to
`Rugrats.exe` yourself.

In the game, the scene plays in its level (in gameplay, not in cutscenes). Added characters have no collision.
Debug: `RUGRATS_POSEFILE=<path>` uses another file, `RUGRATS_POSELOG=1` logs what it loads and where it puts
everyone.

A `.pose.json` holds only our own numbers (rotations, positions, times), so it can be shared. Hand it over when a
scene is done and it gets built into the game.

## Keys

| Key | Does |
| --- | --- |
| Left-drag / right-drag / wheel | orbit / pan / zoom |
| R / G | rotate bone / move actor |
| L | local or world axes |
| F | focus on the selected actor |
| Shift+click | put the selected actor on the clicked spot |
| Space | play / pause |
| K | set key |
| , and . | previous / next key |
| Del | delete the selected key |
| Ctrl+Z / Ctrl+Y | undo / redo |
| Ctrl+S | save project |
