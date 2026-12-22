/* hub_actors.h - the Hub World characters (DiDi, Stu, Angelica, Phil and Lil, Chuckie and Susie: posed actors,
   their props, the kickball). Part of hooks.c: included once, at this spot in it (it uses hooks.c's statics and
   hooks.c uses its). Split out on 2026-12-17 to keep hooks.c under the release check's size limit. */
/* ---- Posed parents: DiDi at the kitchen sink, Stu at the basement computer (Hub World Enhancements, 2026-11-26, user)
   DiDi = character id 0x10 (LP 3), Stu = 0xf (LP 0xa), 16 bones each; both are parked in room 0 by the front door in
   the hub. With the option on, in db 1 gameplay each is placed every game frame (same path as Grandpa: Euler 0,
   position + 8004a218 when not there yet, bone quaternions into the skeleton obj+0x154, 8002b240) with a standing idle
   read once from the player's disc (CINEPAK4.BIN at LBA 35194, stream 1, packets 426..536 = 111 poses of the two of
   them waiting in the house; streamed cutscene files interleave 4 streams, every data sector = u32 stream id + one
   packet laid out as in OPEN.BIN), played forwards then backwards, plus a pose added on top (rot: rotations in each
   bone's own frame, base + amp * wave, wave = sin for x / y, cos for z, at hz, phase in turns). Not during streamed
   cutscenes. No collision of their own.
   DiDi (25441,-471,18800, yaw 0 = facing the window) washes up: waist 9 x +30 leans her in, shoulders 10/13 keep the
   upper arms above the counter edge (the right arm dipped through it at x -70 / swing 6), elbows 11/14 put both hands
   in the basin, the right hand circles at 2.2 Hz. Axes (DiDi): shoulder x < 0 = forward, z toward the body = +z left
   (10) / -z right (13); elbow x < 0 = bend; waist x > 0 = lean forward.
   Stu (18385,7050,-12700, yaw 90 = facing the desk) sits on the basement box (moved, see stu_box) typing: hips 1/5
   x -85 (thighs forward), knees 2/6 x +85 (shins down, feet under the desk), waist +20, shoulders 10/13 (-45,0,+-35),
   elbows: far arm 11 bends on y (-55), near arm 14 on x (-55) (Stu's two elbows differ), both tap at 4 Hz in turn; head 16 y -40 faces the monitor (the idle looks off to the side). Hands (2026-11-26, user: flat,
   thumbs in, right hand on the right of the keyboard, on top of the keys): left wrist 12 x +80; the right wrist's axes
   differ (x bends it up / down: x +80 pushes it into the desk, x -80 = palm UP with the thumb out, which the user
   caught), so 15 = entries y +80, z +90 in that order (palm down, fingers forward); right shoulder z -22 (was -35) moves that hand out to
   the right end; right elbow 14 x -68 and left arm 10 (-55,0,40) + 11 y -35 keep both hands just on top of the keys.
   Debug (prefix DIDI or STU): RUGRATS_<p>=0/1, <p>LOG=1, <p>ID=<hex>, <p>CLIP=lba,nsec,stream,f0,f1 (stream -1 =
   OPEN.BIN layout), <p>POS=x,y,z[,yaw deg], <p>ROT=bone:ax,ay,az[:amx,amy,amz[:phase]];... (replaces the pose; "x" =
   none), <p>HZ=<rate>. RUGRATS_OBJMOVE=<hex obj>,x,y,z[,ry] moves any object every game frame (tests). */
#define PA_MAXF 256
#define PA_MAXB 24
typedef struct { int bone; double a[3], amp[3], ph; } PaRot;
typedef struct { double t; int n; PaRot r[6]; } PaKey;   /* key pose t seconds into the cycle (amp / ph unused) */
typedef struct {
    const char *name, *env;                  /* log name, env prefix */
    uint32_t id, lba, nsec; int stream, f0, f1;
    int32_t pos[3]; double yaw, hz;
    int nrot; PaRot rot[16];
    int ok, nf, nb, lg, cfg; int32_t pos0[3]; uint8_t bi[PA_MAXB]; int16_t q[PA_MAXF][PA_MAXB][4];
    uint32_t ticks;                          /* game ticks posed (saved in states) */
    uint32_t obj;                            /* the object placed this visit (hooks_posed_obj), 0 = none */
    uint32_t low[6];                         /* meshes of the legs (bones 1 2 3 5 6 7), drawn behind the rest */
    double rate;                             /* clip poses per second (0 = 30) */
    double munch, reach;                     /* reach cycle (reach > 0): `munch` passes of the clip (forwards + back),
                                                then `reach` seconds on the clip's first pose with rr[] added, weight
                                                0 -> 1 -> 0 (Angelica dips into her cookie box) */
    int nreach; PaRot rr[6];
    double kcyc, kph;                        /* key track (nkey > 0): cycle length s, phase offset s */
    double kvar;                             /* variation (0 = none): each pass of the track gets its own speed
                                                (length kcyc * 1 +- kvar/2), a rest after it (fills a slot of
                                                kcyc * (1 + kvar)) and its own reach (angles * 1 +- kvar/2), all
                                                from a hash of the pass number and the actor id */
    int kfix;                                /* kvar varies timing only, not the key angles */
    int nkey; PaKey key[12];                 /* poses added on top, eased from key to key and from the last back to the
                                                first (bones missing from a key count as 0) */
    int kspline;                             /* key track as a Catmull-Rom spline through the keys (no stop at each) */
    int kdrive; double kext;                 /* key track time set from outside each frame (kickball): s = kext */
    uint32_t skelx;                          /* phantom: poses this skeleton instead of the object's, and the object is
                                                neither moved nor turned (Susie: drawn a second time with Chuckie's
                                                object, kb_draw) */
} PosedActor;
static PosedActor pa_didi = { "didi", "DIDI", 0x10, 35194, 4512, 1, 426, 536, { 25441, -471, 18800 }, 0, 2.2, 5, {
    {  9, {  30, 0,   0 }, { 1, 2, 0 }, 0.00 },     /* waist: leaning in over the counter, a little sway */
    { 13, { -80, 0, -38 }, { 3, 0, 8 }, 0.00 },     /* right shoulder: upper arm over the counter edge, scrubbing */
    { 14, { -50, 0,   0 }, { 6, 0, 0 }, 0.10 },     /* right elbow: forearm down into the basin */
    { 10, { -80, 0,  38 }, { 2, 0, 2 }, 0.35 },     /* left shoulder: holding the dish, moves a little */
    { 11, { -50, 0,   0 }, { 3, 0, 0 }, 0.45 },     /* left elbow */
} };
static PosedActor pa_stu = { "stu", "STU", 0xf, 35194, 4512, 1, 426, 536, { 18385, 7050, -12610 }, 90, 4.0, 13, {
    {  1, { -85, 0,   0 }, { 0, 0, 0 }, 0.00 },     /* hips: thighs forward on the box */
    {  5, { -85, 0,   0 }, { 0, 0, 0 }, 0.00 },
    {  2, {  72, 0,   0 }, { 0, 0, 0 }, 0.00 },     /* knees: shins down, feet under the desk (left 85 -> 72, 2026-11-28, user:
                                                       his left shin and foot clipped into the crate; now kicked forward) */
    {  6, {  85, 0,   0 }, { 0, 0, 0 }, 0.00 },
    {  9, {  20, 0,   0 }, { 0, 1, 0 }, 0.00 },     /* waist: leaning toward the screen */
    { 16, {   0, -40, 0 }, { 0, 0, 0 }, 0.00 },     /* head: the idle looks off to his right; turned to the monitor */
    { 10, { -63, 0,  40 }, { 0, 0, 0 }, 0.00 },     /* left shoulder: hand on the left half of the keyboard (-55 -> -63, 2026-11-28:
                                                       both hands sat a little below the sloped key tops; keys drew over the fingers) */
    { 11, {   0, -35, 0 }, { 0, 5, 0 }, 0.50 },     /* left elbow (bends on y): typing, hand resting on the keys */
    { 12, {  80, 0,   0 }, { 0, 0, 0 }, 0.00 },     /* left wrist: flat, thumb inward (idle: hanging, palm forward) */
    { 13, { -52, 0, -35 }, { 0, 0, 0 }, 0.00 },     /* right shoulder / elbow: hand on the right half of the keys, back from
                                                       (shoulder -44 -> -52, same day: hands below the key tops) */
    { 14, { -90, 0,   0 }, { 0, 0, 0 }, 0.00 },     /*   the tower that stands in front of the keyboard's right end (elbow -75 -> -90) */
    { 15, { -14.4, -35.2, -3.6 }, { 0, 0, 0 }, 0.00 },  /* right wrist: hand flat on the keys, fingers toward the monitor turned
                                                       50 deg inward (solvefor.py tilt 0 flip yaw -50: the flat hand is about as deep
                                                       as the keyboard, pointed straight it reached over the far edge into the monitor) */
    { 15, {   0, 0,   0 }, { 0, 0, 12 }, 0.00 },    /* tap: joint z = the hand's width axis -> fingers up / down */
    /* Right hand, 2026-11-28 (user, three rounds: hand rocked sideways, then clipped into the keyboard). The old wrist
       entries (x +40, y +80, z +90 + an x tap) were tuned by eye and partly while watching the LEFT hand. Now solved:
       RUGRATS_STUHANDLOG=15 logs the hand mesh's GTE matrix (camera space) and extents. The mesh is a flat 9-vertex
       card (fingers painted on, one-sided): local x = fingers (19..425), z = width, y = card normal (face = -y). The
       joint's rotation axes are a MIRRORED frame of the mesh frame (det -1) and entries apply as Rx*Ry*Rz in it
       (verified: predicted matrices of four combined angles to 0.003). Wrist angles above = the turn that maps the
       measured matrix (freecam 15800,6050,-13700,0,0, no wrist entries) to fingers -> monitor, face up; re-solve if the
       arm entries change (scratch solvefor.py, notes in HANDOFF). */
} };
/* Angelica under the backyard tree (2026-12-17, user): sits on the lawn with her back to the trunk (tree prop 565,
   trunk centre 27530,42443, floor y 1393), in the notch of its flared foot that faces the yard (40 degrees from +x
   toward +z), legs out and apart, her cookie box on the lawn just past her feet, open end toward her (the one she
   holds in Cookie Race, hubrooms.c tree_box: placed so that nothing of her but her hands goes into it), eating. Her arms and head play the cookie-eating shot of a Cookie Race cutscene read once from the player's disc:
   CINEPAKE.BIN (LBA 84314, 3936 sectors) stream 0, packets 63..91 (both hands at her mouth, the right one feeding,
   head tipping back as she swallows; 18.75 packets/s as in the cutscene; searched: every cutscene stream, hands near
   her mouth, only this one and two short ones elsewhere). The cutscenes only move upper bodies (legs stand), so the seat
   is added: hips 1/5 x -85 = thighs forward on the lawn, z -25 / +25 = apart. Between every two munches she reaches
   down into the box (rr[]). Hub id 0x258, parked in room 0 by the front door in the house like DiDi / Stu. Yaw 125 =
   facing the yard (the clip faces -z at yaw 0). Debug prefix ANGEL (as DIDI / STU) plus RUGRATS_ANGELREACH=<same
   syntax as ROT> (replaces rr[]). */
/* Arms up and down (2026-12-17, user: "looks like she's smashing her hands together; make her arms move up and down
   instead of left and right"): the clip's packets only swing both hands apart and together in front of her chest
   (FK: hands 130..860 apart, never nearer than ~400 to her mouth), so the clip now holds packet 63 and the arms play
   a key track instead: one hand down into the box (its arm's rr angles below, waist 42), up to her mouth (AN_RM /
   AN_LM, solved with the FK that solve2.py used, packet 63 + waist 10: hand centre ~60 in front of the face vertex at
   the mouth line just above her chin, no hand / forearm vertex behind the face surface; higher and it goes into the
   jutting face. 2026-12-17, user: the first version (head dipped 15, hand aimed under the nose) put her hands into
   her head; scratch ang/solvem4.py) and a pause there while she eats, then the other hand; the free hand waits halfway down (its rr * 0.6). 5.2 s, each pass
   its own speed / pause (kvar; .kfix: no angle scaling, it pushed the hands into her head). The munch / reach cycle is off (rr[] kept for RUGRATS_ANGELCYC tests). */
#define AN_RIN  { 13, { -26, 0, 3 } }, { 14, { 0, -13, 0 } }        /* right hand in the box */
#define AN_RHALF { 13, { -16, 0, 2 } }, { 14, { 0, -8, 0 } }        /*   halfway */
#define AN_LIN  { 10, { -18, -8, -25 } }, { 11, { -10, 8, 0 } }     /* left hand in the box */
#define AN_LHALF { 10, { -11, -5, -15 } }, { 11, { -6, 5, 0 } }
#define AN_RM   { 13, { -36, -1, -31 } }, { 14, { 22, -27, -1 } }   /* right hand at her mouth */
#define AN_LM   { 10, { -19, -22, -62 } }, { 11, { 0, 8, -1 } }     /* left hand at her mouth */
#define AN_W(x) { 9, { x, 0, 0 } }
static PosedActor pa_angel = { "angelica", "ANGEL", 0x258, 84314, 3936, 0, 63, 64, { 28488, 1243, 43247 }, 125, 0, 2, {
    {  1, { -85, 0, -25 }, { 0, 0, 0 }, 0.00 },     /* hips: thighs forward on the lawn, legs apart around the box */
    {  5, { -85, 0,  25 }, { 0, 0, 0 }, 0.00 },
}, .rate = 0.5, .kcyc = 5.2, .kvar = 0.25, .kfix = 1, .nkey = 8, .key = {
        { 0.0, 5, { AN_W(42), AN_RIN, AN_LHALF } },    /* right hand in the box */
        { 0.5, 5, { AN_W(42), AN_RIN, AN_LHALF } },    /* (takes a cookie) */
        { 1.3, 5, { AN_W(10), AN_RM, AN_LHALF } },     /* right hand at her mouth */
        { 2.3, 5, { AN_W(10), AN_RM, AN_LHALF } },     /* (eats) */
        { 2.6, 5, { AN_W(42), AN_LIN, AN_RHALF } },    /* left hand in the box */
        { 3.1, 5, { AN_W(42), AN_LIN, AN_RHALF } },
        { 3.9, 5, { AN_W(10), AN_LM, AN_RHALF } },     /* left hand at her mouth */
        { 4.9, 5, { AN_W(10), AN_LM, AN_RHALF } },
}, .nreach = 5, .rr = {
    /* Both wrists into the box's open end (pelvis frame: 100 to each side, 400..440 ahead, about 90 under its rim),
       solved offline with forward kinematics of packet 63 (scratch solve2.py; Angelica's upper arm lies along its
       bone's local x, so x only twists it). Checked against the box's volume: in the munch passes nothing of her is
       in it, in the reach only forearms and hands (through the open end). */
    {  9, {  42,  0,  0 }, { 0, 0, 0 }, 0.00 },     /* waist: leans in over the box */
    { 10, { -18, -8, -25 }, { 0, 0, 0 }, 0.00 },    /* left shoulder / elbow */
    { 11, { -10,  8,  0 }, { 0, 0, 0 }, 0.00 },
    { 13, { -26,  0,  3 }, { 0, 0, 0 }, 0.00 },     /* right shoulder / elbow */
    { 14, {   0, -13, 0 }, { 0, 0, 0 }, 0.00 },
} };
/* Phil and Lil in the backyard sandbox (2026-12-17, user): both sit in the sand in front of where Tommy stood in the
   user's save (17093,1163,33674, facing +z; sandbox prop 32 centred 16929,1106,34642), one to his front left, one to
   his front right (+x is his right: Phil, duck on his overalls; Lil -x), 1300 apart and 800 ahead of him, facing each
   other across the sandbox's middle, the yard's sand bucket (twin_bucket) between their feet, scooping sand into it.
   Seat: the Circus Angelicus cutscene, where both sit on the floor with their legs out (CINEPAKA.BIN, LBA 58082, 9160
   sectors, stream 1, packets 70..180: an almost still stretch; searched every cutscene stream for twins with a low
   pelvis / hands near the floor: this is the only one where both sit, no scooping motion anywhere). Clip facing at
   yaw 0 (the legs' bisector): Phil -28 degrees from +x, Lil -84, so yaw = wanted - that (Phil faces -x: -152; Lil
   +x: 84). Pelvis over the sand (y 1395): Phil 107, Lil 171 (their own seat heights in the clip).
   The scooping is a key track (key[], 7 s): one hand down into the sand at that side, up over the bucket rim, a dip
   into it (the sand drops), up, back; then the other hand. Solved offline with forward kinematics of the seat
   (scratch tw/keys.py: hand centre to targets 45 over the sand 160 ahead / 360 out, and 600 over the sand 440 ahead,
   just inside the rim). The waist (9) leans at most ~15 forward (x) and 25 sideways (z) with little twist (y): their
   heads are big, so more swung them around (first tries had 35-80). Variation (2026-12-17, user: "moving perfectly in
   sync, looks weird": Lil ran exactly half a cycle behind, and the track's second half mirrors its first, so her
   left-hand scoop met his right-hand one): own cycle lengths (7.0 / 7.9 s) and phases, kvar 0.35 = every pass its
   own speed (+-17%), pause and reach (+-17%), and a slow head sway at different rates (hz, rot[] on bone 16).
   Ids 0x261 / 0x260 (parked in room 0 by the front door like the others). Debug prefixes PHIL / LIL (as ANGEL), plus
   RUGRATS_<p>KVAR=<variation> and RUGRATS_<p>KEYS=cycle,phase|t:<ROT syntax>|t:... (replaces the key track; not '/': Git Bash rewrites those as
   paths). */
#define TWIN_SEAT 58082, 9160, 1, 70, 180
static PosedActor pa_phil = { "phil", "PHIL", 0x261, TWIN_SEAT, { 17743, 1288, 34474 }, -152, 0.11, 1, {
    { 16, { 0, 0, 0 }, { 3, 7, 0 }, 0.00 },     /* head: slow look around (y turn, x nod) */
}, .kcyc = 7.0, .kph = 0, .kvar = 0.35, .nkey = 12, .key = {
        { 0.0, 0, { { 0 } } },   /* rest */
        { 0.8, 3, { { 9, { 12, 6, -24 } }, { 13, { 8, 20, 0 } }, { 14, { 10, -8, 0 } } } },   /* right hand into the sand at its side */
        { 1.2, 3, { { 9, { 12, 6, -24 } }, { 13, { 8, 20, 0 } }, { 14, { 10, -8, 0 } } } },   /* (holds) */
        { 2.0, 3, { { 9, { 12, 6, 8 } }, { 13, { -59, 46, 22 } }, { 14, { 46, 41, 0 } } } },   /* up over the bucket rim */
        { 2.4, 3, { { 9, { 10, 8, 8 } }, { 13, { -54, 54, 0 } }, { 14, { 36, 16, 0 } } } },   /* dips in: sand drops */
        { 2.8, 3, { { 9, { 12, 6, 8 } }, { 13, { -59, 46, 22 } }, { 14, { 46, 41, 0 } } } },   /* up again */
        { 3.5, 0, { { 0 } } },   /* rest */
        { 4.3, 3, { { 9, { 14, -8, 24 } }, { 10, { -12, -17, 8 } }, { 11, { 10, 0, 8 } } } },   /* left hand into the sand */
        { 4.7, 3, { { 9, { 14, -8, 24 } }, { 10, { -12, -17, 8 } }, { 11, { 10, 0, 8 } } } },   /* (holds) */
        { 5.5, 3, { { 9, { 12, -8, -8 } }, { 10, { -80, -44, 32 } }, { 11, { -56, -22, 24 } } } },   /* up over the rim */
        { 5.9, 3, { { 9, { 12, -8, -8 } }, { 10, { -76, -45, 32 } }, { 11, { -23, -23, 16 } } } },   /* dips in */
        { 6.3, 3, { { 9, { 12, -8, -8 } }, { 10, { -80, -44, 32 } }, { 11, { -56, -22, 24 } } } },   /* up again */
} };
static PosedActor pa_lil = { "lil", "LIL", 0x260, TWIN_SEAT, { 16443, 1224, 34474 }, 84, 0.083, 1, {
    { 16, { 0, 0, 0 }, { -3, 8, 0 }, 0.30 },
}, .kcyc = 7.9, .kph = 2.3, .kvar = 0.35, .nkey = 12, .key = {
        { 0.0, 0, { { 0 } } },   /* rest */
        { 0.8, 3, { { 9, { 15, 8, -25 } }, { 13, { -2, 27, -10 } }, { 14, { 0, 0, 1 } } } },   /* right hand into the sand at its side */
        { 1.2, 3, { { 9, { 15, 8, -25 } }, { 13, { -2, 27, -10 } }, { 14, { 0, 0, 1 } } } },   /* (holds) */
        { 2.0, 3, { { 9, { 12, 8, 0 } }, { 13, { -76, 66, -32 } }, { 14, { 32, 32, 32 } } } },   /* up over the bucket rim */
        { 2.4, 3, { { 9, { 12, 8, 4 } }, { 13, { -43, 78, -3 } }, { 14, { 11, 32, 16 } } } },   /* dips in: sand drops */
        { 2.8, 3, { { 9, { 12, 8, 0 } }, { 13, { -76, 66, -32 } }, { 14, { 32, 32, 32 } } } },   /* up again */
        { 3.5, 0, { { 0 } } },   /* rest */
        { 4.3, 3, { { 9, { 15, -8, 25 } }, { 10, { -32, 0, 9 } }, { 11, { 0, 0, -8 } } } },   /* left hand into the sand */
        { 4.7, 3, { { 9, { 15, -8, 25 } }, { 10, { -32, 0, 9 } }, { 11, { 0, 0, -8 } } } },   /* (holds) */
        { 5.5, 3, { { 9, { 12, -8, -4 } }, { 10, { -76, -84, 4 } }, { 11, { -43, -24, 24 } } } },   /* up over the rim */
        { 5.9, 3, { { 9, { 12, -8, -8 } }, { 10, { -88, -28, 32 } }, { 11, { -32, -16, 24 } } } },   /* dips in */
        { 6.3, 3, { { 9, { 12, -8, -4 } }, { 10, { -76, -84, 4 } }, { 11, { -43, -24, 24 } } } },   /* up again */
} };
/* Chuckie and Susie kick a ball back and forth in the backyard (Hub World Enhancements, 2026-12-17, user: one in front
   of where Tommy stood in the save, the other ~10 feet away, kicking the nearby ball between them; Susie is otherwise
   only in Mini Golf). Tommy in the save: 621,1163,32549, angle 146/4096 = 12.8 degrees (forward f = 0.2221, 0.9750
   in x, z; +x = his right). Chuckie (0x6f0, parked in the hub) stands 1150 ahead of him facing along f, Susie 5000
   further on (a toddler is ~1450-1800 units tall: ~500 a foot) facing back (first 800 ahead: he stood in Tommy's
   arms from the save's camera). Lawn y 1411 (the ball's bottom).
   Susie has no object, skeleton or model in the hub: her skeleton (HIE skeleton 37, 15 parts) and its 15 models
   (banks 1173..1187, 9180 bytes) come from Mini Golf hole 1's files (DB23HIE.BIN / DB23MOD.BIN, the same bytes in
   every hole) on the player's disc, built once into RAM at KB_RAM (kb_skel_put; rewritten whenever missing, e.g.
   after loading an older state): the skeleton as in the file with each part's model id (+36) replaced by the model's
   address, each model as in the file with +0 = 1, +4 = its bank id and the offsets +0xc / +0x14 / +0x18 / +0x1c
   made addresses (exactly what the game's own loader leaves for Chuckie's, checked against a hub RAM dump). Her
   textures are on the shared character page (DB00 CHARACTR.RAW, VRAM 576..959 x 256..511, loaded for every level):
   every texel and palette her faces use is identical in the hub and in golf (checked in VRAM dumps). She is drawn
   as a second draw of Chuckie's object (kb_draw, after his: skeleton pointer, position and draw stamp swapped in,
   his part-matrix buffer kept), so she needs no object of her own; her pose is a posed actor of its own whose
   skeleton is hers (`skelx`, the object is left alone).
   Both stand: no cutscene has Susie, and the babies' bone rotations carry over between their skeletons (same bone
   numbering; checked offline by forward kinematics): Chuckie's quiet standing stretch in the House cutscene
   (CINEPAK3.BIN, LBA 29578, 5617 sectors, stream 0, packets 151..250: upright, feet level, a little motion). Clip
   facing at yaw 0: -46 degrees from +x (feet line, both skeletons), so yaw = wanted + 46. Pelvis over the floor:
   Chuckie 346, Susie 438 (she is taller: 1808 vs 1471). They play the clip at different rates (24 / 19 a second)
   with their own head sway, heads turned back 31 to face front and tipped 21 down (the clip has Chuckie looking 30.6 to
   his side and 19 up: head local z had y -0.33 by FK; 2026-12-17, user: they looked away from each other, then
   "still looking upwards a bit"; head x + = down); Susie's shoulders (10 / 13 z +-62, y -+8) bring her arms down from the level hold the
   clip gives them on her skeleton. Right leg = bones 5 hip, 6 knee, 7 ankle in both: hip +x swings it back, knee +x bends
   it, ankle +x points the toe down, waist 9 +x leans forward. The kick (KB_KEYS, a Catmull-Rom key track so the leg
   does not stop at each key, 1.15 s): wind up (leg back, knee bent), swing through with the knee still bent and the
   toe lifted (keeps the foot out of the lawn: worst dip 11), straighten at the ball, follow through, back. The toe
   meets the ball 0.47 s in, ~210 ahead of the hip and ~60 up: the ball rests with its centre 400 ahead of the
   kicker's hip and 225 (Chuckie) / 146 (Susie) to the right, touching the toe. kickball: 3 s slots, kicker
   alternating; the ball leaves at the touch, rolls to the other's spot in 1.4..2.1 s (slowing to a stop), with a
   first hop of 50..180, both from a hash of the slot number; it rolls (turned about the horizontal axis across its
   path by distance / radius 279). The ball is the yard's purple ball with orange spots (prop 0x48c, spawned at
   3190,1132,40862, room 38's prop list), moved like the twins' bucket and not pickable while the option is on.
   Debug prefixes CHUCKIE / SUSIE (as ANGEL). */
#define KB_RAM 0x80780000u        /* free: draw packet ring up to 0x80700000, hub heap extension 0x80700000..0x80780000,
                                     leaf / arch / door pieces from 0x807FF000 */
#define KB_MAGIC 0x45495355u
#define KB_CLIP 29578, 5617, 0, 151, 250
#define KB_KEYS .kspline = 1, .kdrive = 1, .kcyc = 1.15, .nkey = 6, .key = { \
        { 0.00, 0, { { 0 } } },                                                                                 /* rest */ \
        { 0.28, 4, { { 5, { 35, 0, 0 } }, { 6, { 65, 0, 0 } }, { 7, { 10, 0, 0 } }, { 9, { -6, 0, 0 } } } },     /* wind up */ \
        { 0.40, 3, { { 5, { 2, 0, 0 } }, { 6, { 80, 0, 0 } }, { 7, { -25, 0, 0 } } } },                          /* swing, toe up */ \
        { 0.48, 4, { { 5, { -30, 0, 0 } }, { 6, { 22, 0, 0 } }, { 7, { -15, 0, 0 } }, { 9, { 5, 0, 0 } } } },    /* through the ball */ \
        { 0.62, 4, { { 5, { -50, 0, 0 } }, { 6, { 10, 0, 0 } }, { 7, { -5, 0, 0 } }, { 9, { 8, 0, 0 } } } },     /* follow through */ \
        { 1.15, 0, { { 0 } } } }
static PosedActor pa_chuckie = { "chuckie", "CHUCKIE", 0x6f0, KB_CLIP, { 876, 1065, 33670 }, 123.2, 0.07, 1, {
    { 16, { 21, -31, 0 }, { 2, 6, 0 }, 0.00 },  /* head: back to the front (the clip turns it 30.6 and tips it 19 up),
                                                    slow look around */
}, .rate = 24, KB_KEYS };
static PosedActor pa_susie = { "susie", "SUSIE", 0x6f0, KB_CLIP, { 1987, 973, 38545 }, -56.8, 0.09, 3, {
    { 16, { 21, -31, 0 }, { -2, 7, 0 }, 0.25 },
    { 10, { 0, -8, 62 }, { 0, 0, 0 }, 0.00 },   /* arms down: Chuckie's clip holds them out level on her shoulders */
    { 13, { 0, 8, -62 }, { 0, 0, 0 }, 0.00 },
}, .rate = 19, .skelx = KB_RAM + 0x10, KB_KEYS };
static uint8_t *kb_img; static uint32_t kb_len; static int kb_state;   /* Susie's RAM image; 1 built, -1 failed */
static uint32_t kb_r32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static void kb_w32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }
static uint8_t *kb_file(uint32_t usa_lba, uint32_t size) {   /* a file of the player's disc (USA LBAs) */
    const uint32_t lba = disc_lba(usa_lba);
    uint8_t *b = lba ? malloc(size) : NULL;
    static uint8_t sec[2352];
    for (uint32_t i = 0; b && i * 2048 < size; i++) {
        if (!cd_disc_read(lba + i, sec)) { free(b); return NULL; }
        memcpy(b + i * 2048, sec + 24, size - i * 2048 < 2048 ? size - i * 2048 : 2048);
    }
    return b;
}
static int kb_build(void) {
    if (kb_state) return kb_state > 0;
    kb_state = -1;
    enum { HIE_LBA = 125211, HIE_SIZE = 5016, MOD_LBA = 125217, MOD_SIZE = 109556, SKEL = 37, ROOM = 0x300 + 0x10000 };
    uint8_t *h = kb_file(HIE_LBA, HIE_SIZE), *m = kb_file(MOD_LBA, MOD_SIZE);
    int ok = 0;
    if (h && m && kb_r32(m) == 0xc0de0001u && (kb_img = calloc(1, ROOM)) != NULL) {
        const uint32_t so = kb_r32(h + 4 * SKEL), np = so + 2 <= HIE_SIZE ? (uint32_t)(h[so] | h[so + 1] << 8) : 0;
        const uint32_t cnt = kb_r32(m + 4), base = 8 + 4 * cnt;
        if (np == 15 && so + 52 + 40 * np <= HIE_SIZE && base < MOD_SIZE) {
            memcpy(kb_img + 0x10, h + so, 52 + 40 * np);
            uint32_t at = 0x300;
            ok = 1;
            for (uint32_t k = 0; k < np && ok; k++) {
                uint8_t *part = kb_img + 0x10 + 52 + 40 * k;
                const uint32_t id = kb_r32(part + 36);
                uint32_t off = 0xFFFFFFFFu, end = MOD_SIZE - base;
                for (uint32_t e = 0; e < cnt; e++) if (kb_r32(m + 8 + 4 * e) >> 21 == id) off = kb_r32(m + 8 + 4 * e) & 0x1FFFFF;
                for (uint32_t e = 0; e < cnt; e++) { const uint32_t o = kb_r32(m + 8 + 4 * e) & 0x1FFFFF; if (o > off && o < end) end = o; }
                const uint32_t len = off == 0xFFFFFFFFu ? 0 : end - off;
                if (len < 0x24 || at + len > ROOM) { ok = 0; break; }
                uint8_t *r = kb_img + at;
                memcpy(r, m + base + off, len);
                const uint32_t ra = KB_RAM + at;
                kb_w32(r, 1); kb_w32(r + 4, id);
                static const uint8_t rel[4] = { 0x0c, 0x14, 0x18, 0x1c };
                for (int i = 0; i < 4; i++) { const uint32_t v = kb_r32(r + rel[i]); if (v) kb_w32(r + rel[i], v + ra); }
                kb_w32(part + 36, ra);
                at += (len + 3) & ~3u;
            }
            kb_len = at;
            kb_w32(kb_img, KB_MAGIC); kb_w32(kb_img + 4, kb_len);
        }
    }
    free(h); free(m);
    if (ok) kb_state = 1; else { free(kb_img); kb_img = NULL; }
    rt_logf("kickball: Susie's skeleton and models %s (%u bytes at %08x)\n", ok ? "built" : "NOT built", kb_len, KB_RAM);
    return ok;
}
static int kb_skel_put(void) {   /* Susie in RAM (again whenever missing) */
    if (!kb_build()) return 0;
    if (mem_r32(KB_RAM) != KB_MAGIC || mem_r32(KB_RAM + 4) != kb_len) memcpy(ram + (KB_RAM & 0x7FFFFFu), kb_img, kb_len);
    return 1;
}
static char *pa_getenv(const PosedActor *a, const char *suffix) {
    char n[64]; snprintf(n, sizeof n, "RUGRATS_%s%s", a->env, suffix); return getenv(n);
}
static int pa_parse_rot(const char *e, PaRot *out, int max) {   /* "bone:ax,ay,az[:amx,amy,amz[:phase]];..." ("x" = none) */
    int k = 0;
    while (*e && k < max) {
        PaRot *r = &out[k];
        int n = 0;
        memset(r, 0, sizeof *r);
        if (sscanf(e, "%d:%lf,%lf,%lf%n", &r->bone, &r->a[0], &r->a[1], &r->a[2], &n) < 4) break;
        e += n;
        if (*e == ':' && sscanf(e, ":%lf,%lf,%lf%n", &r->amp[0], &r->amp[1], &r->amp[2], &n) >= 3) e += n;
        if (*e == ':' && sscanf(e, ":%lf%n", &r->ph, &n) >= 1) e += n;
        k++;
        if (*e == ';') e++; else break;
    }
    return k;
}
static void pa_cfg(PosedActor *a) {
    if (a->cfg) return;
    a->cfg = 1;
    const char *e;
    if ((e = pa_getenv(a, "CLIP"))) sscanf(e, "%u,%u,%d,%d,%d", &a->lba, &a->nsec, &a->stream, &a->f0, &a->f1);
    if ((e = pa_getenv(a, "ID"))) a->id = (uint32_t)strtoul(e, NULL, 16);
    if ((e = pa_getenv(a, "POS"))) sscanf(e, "%d,%d,%d,%lf", &a->pos[0], &a->pos[1], &a->pos[2], &a->yaw);
    a->lg = pa_getenv(a, "LOG") != NULL;
    if ((e = pa_getenv(a, "ROT"))) a->nrot = pa_parse_rot(e, a->rot, 16);
    if ((e = pa_getenv(a, "REACH"))) a->nreach = pa_parse_rot(e, a->rr, 6);
    if ((e = pa_getenv(a, "CYC"))) sscanf(e, "%lf,%lf,%lf", &a->munch, &a->reach, &a->rate);   /* munch passes, reach s, rate */
    if ((e = pa_getenv(a, "HZ"))) a->hz = atof(e);
    if ((e = pa_getenv(a, "KVAR"))) a->kvar = atof(e);
    if ((e = pa_getenv(a, "KEYS"))) {   /* cycle,phase|t:<ROT syntax>|t:... ("t:" alone = rest) */
        a->nkey = 0;
        sscanf(e, "%lf,%lf", &a->kcyc, &a->kph);
        for (e = strchr(e, '|'); e && a->nkey < 12; e = strchr(e, '|')) {
            PaKey *k = &a->key[a->nkey++];
            char *c;
            k->t = strtod(e + 1, &c);
            k->n = *c == ':' && c[1] && c[1] != '|' ? pa_parse_rot(c + 1, k->r, 6) : 0;
            e = c;
        }
        if (a->lg) rt_logf("%s: %d keys, cycle %.2f s, phase %.2f s\n", a->name, a->nkey, a->kcyc, a->kph);
    }
}
/* key track: angle of `bone` about axis `ax`, eased from key i (weight 1 - w) to key j */
static double pa_key_angle(const PosedActor *a, int bone, int ax, int i, int j, double w) {
    double v[4] = { 0, 0, 0, 0 };
    const int n = a->nkey, ks[4] = { (i + n - 1) % n, i, j, (j + 1) % n };
    for (int m = 0; m < 4; m++)
        for (int r = 0; r < a->key[ks[m]].n; r++)
            if (a->key[ks[m]].r[r].bone == bone) v[m] = a->key[ks[m]].r[r].a[ax];
    if (!a->kspline) return v[1] + (v[2] - v[1]) * w;
    return 0.5 * (2 * v[1] + (v[2] - v[0]) * w + (2 * v[0] - 5 * v[1] + 4 * v[2] - v[3]) * w * w +
                  (3 * v[1] - v[0] - 3 * v[2] + v[3]) * w * w * w);   /* Catmull-Rom through the keys */
}
static int pa_load(PosedActor *a) {
    if (a->ok) return a->ok > 0;
    a->ok = -1;
    pa_cfg(a);
    static uint8_t sec[2352];
    region_clip(&a->lba, &a->nsec, &a->stream);
    const int pre = a->stream >= 0 ? 4 : 0;
    int want = a->f0;
    for (uint32_t lba = a->lba; lba < a->lba + a->nsec && a->nf < PA_MAXF && want <= a->f1; lba++) {
        if (!cd_disc_read(lba, sec)) break;
        if (sec[18] != 0x08) continue;
        if (pre && (int)cutp_r32(sec + 24, 0) != a->stream) continue;
        const uint8_t *p = sec + 24 + pre;
        const uint32_t w0 = cutp_r32(p, 0);
        if (!w0 || w0 == 0xDDDDDDDDu || w0 == 0xF00DBABEu || w0 == 0xBABED00Du || (int)(w0 & 0xFFFF) != want) continue;
        want++;
        const uint32_t no = cutp_r32(p, 0x10) >> 26, nc = cutp_r32(p, 0x14) >> 26;
        uint32_t o = 0x18 + no * 0x18;
        for (uint32_t i = 0; i < nc && o + 0x10 <= 2048u - pre; i++) {
            const uint32_t nb = p[o + 0xe];
            if (o + 0x10 + nb * 8 > 2048u - pre) break;
            if ((cutp_r32(p, o + 0xc) & 0xFFFF) == a->id) {
                if (a->nf == 0) {
                    if (!nb || nb > PA_MAXB) break;
                    for (int k = 0; k < 3; k++) a->pos0[k] = (int32_t)cutp_r32(p, o + k * 4);
                    a->nb = (int)nb;
                    for (uint32_t b = 0; b < nb; b++) a->bi[b] = (uint8_t)(cutp_r32(p, o + 0x10 + b * 8) >> 26);
                } else if ((int)nb != a->nb) break;
                for (uint32_t b = 0; b < nb; b++) {
                    int32_t q[4]; q_unpack(cutp_r32(p, o + 0x10 + b * 8), cutp_r32(p, o + 0x14 + b * 8), q);
                    for (int k = 0; k < 4; k++) a->q[a->nf][b][k] = (int16_t)q[k];
                }
                a->nf++;
                break;
            }
            o += 0x10 + nb * 8;
        }
    }
    if (a->nf >= 2) a->ok = 1;
    rt_logf("%s: %d poses (lba %u stream %d frames %d..%d id %x), %d bones, clip at %d %d %d\n", a->name, a->nf, a->lba,
            a->stream, a->f0, a->f1, a->id, a->nb, a->pos0[0], a->pos0[1], a->pos0[2]);
    return a->ok > 0;
}
static int pa_on(PosedActor *a) {
    const char *e = pa_getenv(a, "");
    return e ? atoi(e) != 0 : hubrooms_on();
}
/* r = a * b (x,y,z,w; 4096 = 1) */
static void q_mul(const double a[4], const double b[4], double r[4]) {
    r[0] = a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1];
    r[1] = a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0];
    r[2] = a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3];
    r[3] = a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2];
}
/* unit quaternion (x,y,z,w, 1 = 1.0) for rotations about x, then y, then z (degrees) */
static void q_euler(double ax, double ay, double az, double q[4]) {
    const double d = 3.14159265358979 / 360.0;
    const double qx[4] = { sin(ax * d), 0, 0, cos(ax * d) }, qy[4] = { 0, sin(ay * d), 0, cos(ay * d) }, qz[4] = { 0, 0, sin(az * d), cos(az * d) };
    double t[4]; q_mul(qy, qx, t); q_mul(qz, t, q);
}
static void pa_frame(PosedActor *a) {
    if (!pa_on(a) || !pa_load(a)) return;
    uint32_t save[32];
    memcpy(save, cpu.r, sizeof save);
    const uint32_t obj = gcall(0x80073c68u, f_800461f4, a->id, 0, 0, 0);
    const uint32_t skel = a->skelx ? (kb_skel_put() ? a->skelx : 0) : obj ? mem_r32(obj + 0x154) : 0;
    if (!obj || mem_r8(obj + 0xa6) != 1 || !skel) { a->obj = 0; memcpy(cpu.r, save, sizeof cpu.r); return; }
    a->obj = obj;
    {   /* skeleton slot of bone b = byte skel+0x14+b; slot mesh = word skel + slot * 0x28 + 0x58 (draw loop 8003205c) */
        static const uint8_t lb[6] = { 1, 2, 3, 5, 6, 7 };
        for (int k = 0; k < 6; k++) {
            const uint32_t sl = mem_r8(skel + 0x14 + lb[k]);
            a->low[k] = sl == 0xff ? 0 : mem_r32(skel + sl * 0x28u + 0x58u);
        }
    }
    a->ticks += mem_r32(0x800C3F1Cu);
    const int last = a->nf - 1;
    const double rate = a->rate > 0 ? a->rate : 30.0, per = 2.0 * last;
    double ph = fmod(a->ticks / 300.0 * rate, per), wr = 0;   /* wr: weight of rr[] (reach cycle) */
    if (a->reach > 0 && a->munch > 0) {
        const double play = per / rate * a->munch, s = fmod(a->ticks / 300.0, play + a->reach);
        ph = fmod(s * rate, per);
        if (s >= play) { ph = 0; wr = 0.5 - 0.5 * cos(2 * 3.14159265358979 * (s - play) / a->reach); }
        if (a->munch >= 1000) { ph = 0; wr = 1; }   /* test (RUGRATS_<p>CYC=1000,1): hold the reach pose */
    }
    int ki = 0, kj = 0; double kw = 0, kamp = 1;   /* key track: from key ki to kj, eased weight kw, angle scale */
    if (a->nkey > 0 && a->kcyc > 0) {
        double s;
        if (a->kdrive) s = a->kext >= 0 && a->kext < a->kcyc ? a->kext : 0;
        else if (a->kvar > 0) {   /* passes of varying speed / reach in slots of a fixed length, rest in between */
            const double slot = a->kcyc * (1 + a->kvar), T = a->ticks / 300.0 + a->kph;
            const uint32_t n = (uint32_t)(T / slot);
            uint32_t h = n * 2654435761u ^ a->id * 40503u;
            h ^= h >> 15; h *= 2246822519u; h ^= h >> 13;
            const double r1 = (h & 0xFFFF) / 65535.0, r2 = (h >> 16) / 65535.0;
            const double len = a->kcyc * (1 + a->kvar * (r1 - 0.5));   /* <= slot */
            const double ls = T - n * slot;
            s = ls < len ? ls * a->kcyc / len : 0;                       /* past the pass: rest (key 0) */
            if (!a->kfix) kamp = 1 + a->kvar * (r2 - 0.5);
        } else s = fmod(a->ticks / 300.0 + a->kph, a->kcyc);
        ki = a->nkey - 1;
        for (int k = 0; k < a->nkey; k++) if (a->key[k].t <= s) ki = k;
        kj = (ki + 1) % a->nkey;
        const double t0 = a->key[ki].t, t1 = kj ? a->key[kj].t : a->kcyc + a->key[0].t;
        double w = t1 > t0 ? (s < t0 ? s + a->kcyc - t0 : s - t0) / (t1 - t0) : 0;
        if (w < 0) w = 0;
        if (w > 1) w = 1;
        kw = a->kspline ? w : w * w * (3 - 2 * w);
    }
    const double u = ph > last ? per - ph : ph;
    int i = (int)u; if (i >= last) i = last - 1;
    const double t = u - i;
    if (!a->skelx) {
        mem_w16(obj + 0x24, 0); mem_w16(obj + 0x26, 0); mem_w16(obj + 0x28, 0);
        int moved = 0;
        for (int k = 0; k < 3; k++) if ((int32_t)mem_r32(obj + 0x18 + k * 4) != a->pos[k]) { mem_w32(obj + 0x18 + k * 4, (uint32_t)a->pos[k]); moved = 1; }
        if (moved) gcall(0x80074030u, f_8004a218, obj, 0, 0, 0);
    }
    for (int b = 0; b < a->nb; b++) {
        const uint32_t slot = mem_r8(skel + 0x14 + a->bi[b]);
        if (slot == 0xff) continue;
        int32_t qa[4], qb[4], q[4];
        for (int k = 0; k < 4; k++) { qa[k] = a->q[i][b][k]; qb[k] = a->q[i + 1][b][k]; }
        q_blend(qa, qb, t, q);
        if (a->bi[b] == 0 && a->yaw != 0) {   /* turn the whole body about the vertical axis */
            const double h = a->yaw * 3.14159265358979 / 360.0;
            const double y[4] = { 0, sin(h), 0, cos(h) }, v[4] = { q[0], q[1], q[2], q[3] };
            double r[4]; q_mul(y, v, r);
            for (int k = 0; k < 4; k++) q[k] = (int32_t)lround(r[k]);
        }
        for (int r = 0; r < a->nrot; r++) {
            const PaRot *R = &a->rot[r];
            if (R->bone != a->bi[b]) continue;
            const double ang = 2 * 3.14159265358979 * (a->ticks / 300.0 * a->hz + R->ph), sn = sin(ang), cs = cos(ang);
            double e[4], v[4] = { q[0], q[1], q[2], q[3] }, o[4];
            q_euler(R->a[0] + R->amp[0] * sn, R->a[1] + R->amp[1] * sn, R->a[2] + R->amp[2] * cs, e);
            q_mul(v, e, o);
            for (int k = 0; k < 4; k++) q[k] = (int32_t)lround(o[k]);
        }
        if (a->nkey > 0 && a->kcyc > 0) {
            const double ex = kamp * pa_key_angle(a, a->bi[b], 0, ki, kj, kw), ey = kamp * pa_key_angle(a, a->bi[b], 1, ki, kj, kw),
                         ez = kamp * pa_key_angle(a, a->bi[b], 2, ki, kj, kw);
            if (ex != 0 || ey != 0 || ez != 0) {
                double e[4], v[4] = { q[0], q[1], q[2], q[3] }, o[4];
                q_euler(ex, ey, ez, e);
                q_mul(v, e, o);
                for (int k = 0; k < 4; k++) q[k] = (int32_t)lround(o[k]);
            }
        }
        for (int r = 0; r < a->nreach && wr > 0; r++) {
            const PaRot *R = &a->rr[r];
            if (R->bone != a->bi[b]) continue;
            double e[4], v[4] = { q[0], q[1], q[2], q[3] }, o[4];
            q_euler(R->a[0] * wr, R->a[1] * wr, R->a[2] * wr, e);
            q_mul(v, e, o);
            for (int k = 0; k < 4; k++) q[k] = (int32_t)lround(o[k]);
        }
        for (int k = 0; k < 4; k++) mem_w32(skel + slot * 40u + 0x38u + k * 4, (uint32_t)q[k]);
    }
    if (!a->skelx) {
        gcall(0x800740fcu, f_8002b240, obj + 0x18, obj + 0x140, obj + 0x13c, obj + 0x8c);
        mem_w32(obj + 0x148, mem_r32(obj + 0x13c));
    }
    if (a->lg) rt_logf("%s: obj %08x room %d pose %.2f\n", a->name, obj, (int8_t)mem_r8(obj + 0x3b), u);
    if (a->lg) { static int once; if (!once++) for (int b = 0; b < 24; b++) { const uint32_t sl = mem_r8(skel + 0x14 + b); if (sl == 0xff) continue;
        const uint32_t p = skel + 0x34 + sl * 40u; char t[300]; int n = 0;
        for (int k = 0; k < 40; k += 4) n += snprintf(t + n, sizeof t - n, " %08x", mem_r32(p + k));
        rt_logf("%s: bone %d slot %u:%s\n", a->name, b, sl, t); } }
    memcpy(cpu.r, save, sizeof cpu.r);
}
/* Stu's box: the basement crate nearest the desk (prop id obj+150 = 0x2d, one of three, spawned at 16616,7521,-10291)
   moves to 18385,7521,-12200 in front of the keyboard. Its collision is the object's (checked: Tommy hops onto it at a
   moved spot), so nothing else needs moving. Found by id + spawn position in the room prop lists (room table
   *0x800C4A8C, 0x70 per room, props +0x48: nodes {+4 next, +8 obj}); a state saved after the move already has it.
   Also lowered 140 into the floor (y 7521 -> STU_BOX_Y, 2026-11-28, user: "butt cheek polygons" blink in as the camera
   turns): Stu's seat (hips mesh, pose y 7050) reached ~150 below the crate top, so the crate top hid the cheeks and the
   cut line blinked with the sort order. Lifting Stu instead would move his hands off the tuned keyboard pose. Probe:
   RUGRATS_STUPOS y 6900 = whole seat, 6850 = gap under him. A state saved before this has the crate at y 7521: matched
   by its desk position too. RUGRATS_STUBOXY=<y> (test). */
#define STU_BOX_Y 7721   /* 7661 -> 7721 (2026-11-28, user: pieces of his shorts drew over the crate and vanished while the
                            camera turned; the stretched seat still dipped ~60 into the crate top and the depth gaps are
                            larger than that, so the seat now rests on the top instead: probe RUGRATS_STUPOS y +30 still
                            showed teeth, +60 clean, no gap from the side) */
uint32_t stu_box_obj;   /* the crate once found (dcls_run: drawn behind nearer model pixels) */
static void stu_box(void) {
    if (!pa_on(&pa_stu)) return;
    const uint32_t tbl = mem_r32(0x800C4A8Cu);
    const int nrooms = (int)mem_r32(0x800C4A9Cu);
    if (!tbl || nrooms <= 0 || nrooms > 128) return;
    static int by = 0;
    if (!by) { const char *e = getenv("RUGRATS_STUBOXY"); by = e ? atoi(e) : STU_BOX_Y; }
    for (int r = 0; r < nrooms; r++) {
        int g = 0;
        for (uint32_t nd = mem_r32(tbl + (uint32_t)r * 0x70 + 0x48); nd && g < 512; nd = mem_r32(nd + 4), g++) {
            const uint32_t o = mem_r32(nd + 8);
            const int32_t y = o ? (int32_t)mem_r32(o + 0x1c) : 0;
            if (!o || mem_r16(o + 150) != 0x2d || (y != 7521 && y != 7661 && y != by)) continue;   /* 7661: states from before 2026-11-28 noon */
            const int32_t x = (int32_t)mem_r32(o + 0x18), z = (int32_t)mem_r32(o + 0x20);
            if (!((x == 16616 && z == -10291 && y == 7521) || (x == 18385 && z == -12200))) continue;
            stu_box_obj = o;
            if (y == by && x == 18385) return;
            mem_w32(o + 0x18, 18385u); mem_w32(o + 0x1c, (uint32_t)by); mem_w32(o + 0x20, (uint32_t)-12200);
            if (pa_stu.lg) rt_logf("stu: box %08x (room %d) moved to the desk\n", o, r);
            return;
        }
    }
}
/* Stu's computer lifted 70 units (2026-11-26, user: "part of the keyboard isn't rendering right" from the camera by
   Stu's crate). The computer (monitor + keyboard + tower, prop 0x2b at 17389,6190,-14265) stands on the desk (prop 0x3a
   at 17759,7440,-14354); the keyboard's front rows lie almost in the desk top, and from close by (only reachable from
   the moved crate) the desk painted over them: the old exe without any of this does the same, hiding the desk shows the
   whole keyboard. Moving the desk to the front of the room prop list changed nothing (the order comes from depth
   sorting, and the prop-sort fix only hides a face more than its gap behind another prop). Lifting the computer by 70
   (y 6190 -> 6120) puts the keys clearly above the desk; at eye level no gap shows. Same match rule as the crate. */
static void stu_computer(void) {
    if (!pa_on(&pa_stu)) return;
    const uint32_t tbl = mem_r32(0x800C4A8Cu);
    const int nrooms = (int)mem_r32(0x800C4A9Cu);
    if (!tbl || nrooms <= 0 || nrooms > 128) return;
    for (int r = 0; r < nrooms; r++) {
        int g = 0;
        for (uint32_t nd = mem_r32(tbl + (uint32_t)r * 0x70 + 0x48); nd && g < 512; nd = mem_r32(nd + 4), g++) {
            const uint32_t o = mem_r32(nd + 8);
            if (!o || mem_r16(o + 150) != 0x2b || (int32_t)mem_r32(o + 0x18) != 17389 || (int32_t)mem_r32(o + 0x1c) != 6190 ||
                (int32_t)mem_r32(o + 0x20) != -14265) continue;
            mem_w32(o + 0x1c, 6120u);
            if (pa_stu.lg) rt_logf("stu: computer %08x (room %d) lifted\n", o, r);
            return;
        }
    }
}
/* The twins' sand bucket (2026-12-17, user: "place the nearby bucket in between the two"): the yard's yellow toy bucket
   (object / model 1152, upright, rim at local y -256, 464 across; spawned on the lawn by the sandbox at
   17106,1152,31338) moves between Phil's and Lil's feet, its bottom on the sand. It is a pick-up object (bit 0x10000
   of its first word, Triangle action +84): both cleared while it is here, so the scene stays as built. Found by id in
   the room prop lists (as stu_box), wherever it is (the hub's only object 1152), unless Tommy holds it; works on old
   states too. 2026-12-17 (user: the bucket was missing after reloading the level): it had come back at
   10303,1152,38039 with its pick-up bit set, and the first version only took it from its spawn spot or from here.
   Same day (user: turning the camera with the right stick made it vanish): it stayed in the lawn's room list (38,
   where it spawns) while it stands in the sandbox (39, the twins' room); each room's props are drawn only inside that
   room's own screen area, so it was cut off as soon as the lawn's area did not cover it. Now it is moved to the prop
   list of Phil's room (obj+0x3b) when it is found in another one: unlinked with 8001a810, added with 8001a1c0 (the
   list helpers 8004a218 uses on the character lists; 8004a218 itself only handles those), room byte set.
   RUGRATS_TWINBUCKET=x,y,z (test). */
void f_8001a810(void); void f_8001a1c0(void);
static int32_t twin_bkt[3] = { 17093, 1139, 34474 };
static void twin_bucket(void) {
    if (!pa_on(&pa_phil)) return;
    static int cfg;
    if (!cfg) {
        cfg = 1;
        const char *e = getenv("RUGRATS_TWINBUCKET");
        if (e) sscanf(e, "%d,%d,%d", &twin_bkt[0], &twin_bkt[1], &twin_bkt[2]);
    }
    const uint32_t tbl = mem_r32(0x800C4A8Cu);
    const int nrooms = (int)mem_r32(0x800C4A9Cu);
    if (!tbl || nrooms <= 0 || nrooms > 128) return;
    for (int r = 0; r < nrooms; r++) {
        int g = 0;
        for (uint32_t nd = mem_r32(tbl + (uint32_t)r * 0x70 + 0x48); nd && g < 512; nd = mem_r32(nd + 4), g++) {
            const uint32_t o = mem_r32(nd + 8);
            if (!o || mem_r16(o + 150) != 1152) continue;
            const int32_t x = (int32_t)mem_r32(o + 0x18);
            if (o == mem_r32(RCAM_PLAYER + 0x1f0)) return;   /* in Tommy's hands (picked up before the option was on) */
            if (mem_r32(o) & 0x10000u) mem_w32(o, mem_r32(o) & ~0x10000u);
            if (mem_r32(o + 84)) mem_w32(o + 84, 0);
            for (int k = 0; k < 3; k++) mem_w32(o + 0x18 + k * 4, (uint32_t)twin_bkt[k]);
            if (pa_phil.lg && x != twin_bkt[0]) rt_logf("phil: bucket %08x (room %d) moved\n", o, r);
            const int tr = pa_phil.obj ? (int8_t)mem_r8(pa_phil.obj + 0x3b) : -1;   /* the twins' room (the sandbox) */
            if (tr >= 0 && tr < nrooms && r != tr) {   /* move it to that room's prop list, as 8004a218 does for */
                uint32_t save[32];                     /* characters (+0x4c): 8001a810 unlinks, 8001a1c0 adds */
                memcpy(save, cpu.r, sizeof save);
                const uint32_t from = tbl + (uint32_t)r * 0x70 + 0x48, to = tbl + (uint32_t)tr * 0x70 + 0x48;
                gcall(0x8004a2a0u, f_8001a810, from, o, 0, 0);
                mem_w32(to, gcall(0x8004a2c8u, f_8001a1c0, mem_r32(to), o, 0, 0));
                mem_w8(o + 0x3b, (uint8_t)tr);
                memcpy(cpu.r, save, sizeof cpu.r);
                if (pa_phil.lg) rt_logf("phil: bucket %08x prop list of room %d -> %d\n", o, r, tr);
            }
            return;
        }
    }
}
/* kickball (see pa_chuckie): the slot clock, the ball, Susie's draw */
#define KB_SLOT 3.0
#define KB_HIT 0.47
#define KB_BALL_R 279
static uint32_t kb_ticks;                    /* game ticks of the scene (saved in states) */
static const int32_t kb_spot[2][3] = { { 1184, 1132, 34010 }, { 1756, 1132, 38187 } };   /* ball before Chuckie's / Susie's kick */
static void kb_slot(uint32_t *n, double *ls, double *travel, double *hop) {
    const double T = kb_ticks / 300.0;
    *n = (uint32_t)(T / KB_SLOT); *ls = T - *n * KB_SLOT;
    uint32_t h = *n * 2654435761u ^ 0x6f0u * 40503u;
    h ^= h >> 15; h *= 2246822519u; h ^= h >> 13;
    *travel = 1.4 + 0.7 * (h & 0xFFFF) / 65535.0; *hop = 50 + 130 * (h >> 16) / 65535.0;
}
static void kb_time(void) {   /* before the two pa_frame: whose kick, how far into it */
    if (!pa_on(&pa_chuckie)) return;
    kb_ticks += mem_r32(0x800C3F1Cu);
    uint32_t n; double ls, tr, hp;
    kb_slot(&n, &ls, &tr, &hp);
    pa_chuckie.kext = n & 1 ? -1 : ls;
    pa_susie.kext = n & 1 ? ls : -1;
}
static void kb_ball(void) {
    if (!pa_on(&pa_chuckie) || !pa_chuckie.obj) return;
    const uint32_t tbl = mem_r32(0x800C4A8Cu);
    const int nrooms = (int)mem_r32(0x800C4A9Cu);
    if (!tbl || nrooms <= 0 || nrooms > 128) return;
    uint32_t o = 0; int room = -1;
    for (int r = 0; r < nrooms && !o; r++) {
        int g = 0;
        for (uint32_t nd = mem_r32(tbl + (uint32_t)r * 0x70 + 0x48); nd && g < 512; nd = mem_r32(nd + 4), g++) {
            const uint32_t b = mem_r32(nd + 8);
            if (!b || mem_r16(b + 150) != 0x48c) continue;
            const int32_t x = (int32_t)mem_r32(b + 0x18), z = (int32_t)mem_r32(b + 0x20);
            if ((x == 3190 && z == 40862) || (x > 700 && x < 2300 && z > 33500 && z < 38700)) { o = b; room = r; break; }
        }
    }
    if (!o) return;
    if (mem_r32(o) & 0x10000u) mem_w32(o, mem_r32(o) & ~0x10000u);   /* not picked up */
    if (mem_r32(o + 84)) mem_w32(o + 84, 0);
    uint32_t n; double ls, travel, hop;
    kb_slot(&n, &ls, &travel, &hop);
    const int from = n & 1, to = !from;
    double u = 0, lift = 0;
    if (ls >= KB_HIT) {
        const double tt = ls - KB_HIT, w = tt >= travel ? 1 : tt / travel;
        u = 1 - (1 - w) * (1 - w);                                  /* slows to a stop */
        if (tt < 0.45) lift = hop * sin(3.14159265358979 * tt / 0.45);   /* first hop */
    }
    double p[3], d[3], L = 0;
    for (int k = 0; k < 3; k++) { p[k] = kb_spot[from][k] + (kb_spot[to][k] - kb_spot[from][k]) * u; d[k] = kb_spot[1][k] - kb_spot[0][k]; L += d[k] * d[k]; }
    L = sqrt(L);
    p[1] -= lift;
    double s0 = 0;   /* distance from Chuckie's spot along the line: the roll angle */
    for (int k = 0; k < 3; k++) s0 += (p[k] - kb_spot[0][k]) * d[k] / L;
    /* axis = path x down; the angle's sign is the one that looked right in game (2026-12-17, user: the first one, from
       the y-down right-handed derivation, spun the ball backwards) */
    const double th = -s0 / KB_BALL_R, ax[3] = { -d[2] / L, 0, d[0] / L };
    const double c = cos(th), sn = sin(th), t = 1 - c;
    const double M[9] = { c + ax[0] * ax[0] * t, ax[0] * ax[1] * t - ax[2] * sn, ax[0] * ax[2] * t + ax[1] * sn,
                          ax[1] * ax[0] * t + ax[2] * sn, c + ax[1] * ax[1] * t, ax[1] * ax[2] * t - ax[0] * sn,
                          ax[2] * ax[0] * t - ax[1] * sn, ax[2] * ax[1] * t + ax[0] * sn, c + ax[2] * ax[2] * t };
    for (int k = 0; k < 9; k++) mem_w16(o + 4 + 2u * (uint32_t)k, (uint16_t)(int16_t)lround(M[k] * 4096));
    for (int k = 0; k < 3; k++) mem_w32(o + 0x18 + 4u * (uint32_t)k, (uint32_t)(int32_t)lround(p[k]));
    if (pa_chuckie.lg) { static uint32_t lastn = 0xFFFFFFFFu; if (n != lastn) { lastn = n; rt_logf("chuckie: ball %08x (room %d) slot %u kicker %s travel %.2f hop %.0f\n", o, room, n, from ? "susie" : "chuckie", travel, hop); } }
}
static void kb_draw(uint32_t o, uint32_t a1, uint32_t a2, int *in) {   /* after Chuckie's draw: Susie */
    if (vm_draw || !o || o != pa_chuckie.obj || pa_susie.ok <= 0 || !pa_on(&pa_susie) || !kb_skel_put()) return;
    if (mem_r32(0x800C5678u) != 1 || hooks_cutscene_running()) return;
    uint32_t save[32], hi = cpu.hi, lo = cpu.lo;
    memcpy(save, cpu.r, sizeof save);
    const uint32_t sk = mem_r32(o + 0x154), stamp = mem_r32(o + 0x60), mb = mem_r32(o + 0x158);
    const uint32_t mlen = sk ? (uint32_t)(int16_t)mem_r16(sk) * 0x20u : 0;
    static uint8_t keep[PA_MAXB * 0x20];
    if (!sk || mlen > sizeof keep) return;
    int32_t p[3];
    for (int k = 0; k < 3; k++) p[k] = (int32_t)mem_r32(o + 0x18 + 4u * (uint32_t)k);
    if (mb) for (uint32_t i = 0; i < mlen; i++) keep[i] = mem_r8(mb + i);
    mem_w32(o + 0x154, pa_susie.skelx);
    for (int k = 0; k < 3; k++) mem_w32(o + 0x18 + 4u * (uint32_t)k, (uint32_t)pa_susie.pos[k]);
    mem_w32(o + 0x60, mem_r32(0x800C3F24u) - 1u);
    cpu.r[4] = o; cpu.r[5] = a1; cpu.r[6] = a2; cpu.r[31] = ACTOR_LIST_RA;
    if (!obj_draw(f_8003205c, in, DCLS_OBJ)) { *in = 1; f_8003205c(); *in = 0; }
    mem_w32(o + 0x154, sk);
    for (int k = 0; k < 3; k++) mem_w32(o + 0x18 + 4u * (uint32_t)k, (uint32_t)p[k]);
    mem_w32(o + 0x60, stamp);
    if (mb) for (uint32_t i = 0; i < mlen; i++) mem_w8(mb + i, keep[i]);
    memcpy(cpu.r, save, sizeof save);
    cpu.hi = hi; cpu.lo = lo;
}
void hooks_didi_frame(void) {   /* once per game frame (rt_hook_80072bf0) */
    if (mem_r32(0x800C5678u) != 1 || hooks_cutscene_running()) return;
    pa_frame(&pa_didi);
    stu_box();
    stu_computer();
    pa_frame(&pa_stu);
    pa_frame(&pa_angel);
    pa_frame(&pa_phil);
    pa_frame(&pa_lil);
    twin_bucket();
    kb_time();
    pa_frame(&pa_chuckie);
    pa_frame(&pa_susie);
    kb_ball();
    { void hubrooms_tree_box_frame(void); hubrooms_tree_box_frame(); }   /* her cookie box: never picked up */
}
static uint32_t gpa_obj;   /* Grandpa's object while he is placed (hooks_grandpa_frame) */
int hooks_posed_hide_mesh(uint32_t mesh) {   /* debug: RUGRATS_STUHIDE=<bone>[,<bone>...] skips drawing those parts */
    static int n = -1; static int b[8];
    if (n < 0) { n = 0; const char *e = getenv("RUGRATS_STUHIDE"); while (e && *e && n < 8) { b[n++] = atoi(e); e = strchr(e, ','); if (e) e++; } }
    const uint32_t skel = pa_stu.obj ? mem_r32(pa_stu.obj + 0x154) : 0;
    for (int k = 0; k < n && skel; k++) {
        const uint32_t sl = mem_r8(skel + 0x14 + (uint32_t)b[k]);
        if (sl != 0xff && mem_r32(skel + sl * 0x28u + 0x58u) == mesh) return 1;
    }
    return 0;
}
int hooks_posed_low_mesh(uint32_t mesh) {   /* rt_hook_80010000: a lower-leg / foot mesh of Stu */
    static int on = -1;
    if (on < 0) { const char *e = getenv("RUGRATS_POSEDLOW"); on = e ? atoi(e) != 0 : 1; }
    if (!on || !mesh) return 0;
    for (int k = 0; k < 6; k++) if (pa_stu.low[k] == mesh) return 1;
    return 0;
}
/* Stu's longer legs (2026-11-28, user, low camera beside the crate: "his legs should be longer and his feet should at
   least be closer to the floor", then "his knees are a bit too close to his body"). Seated on the crate his feet hung
   half way down it. Shin = 666 / 654 units (foot bones 3 / 7: offset from the knee along the shin's local y), thigh =
   425 / 434 (knee bones 2 / 6: offset from the hip along the thigh's local y). While his object is drawn
   (rt_hook_8003205c) those offsets' y is multiplied (knees by STU_THIGH, feet by STU_SHIN) and put back right after,
   so nothing else (states, cutscenes, collision) ever sees them; the thigh / shin meshes (bones 1 5 / 2 6) are drawn
   with the GTE rotation matrix's local-y column scaled by the same factor (rt_hook_80010000), so a point (x,y,z)
   goes to (x,k*y,z) and the joints meet exactly. Hub posing only (db 1, no streamed cutscene). Skeleton part = skel
   + 0x34 + slot * 40: +0 depth << 16, +4 quaternion x y z w, +0x14 offset x y z from the parent joint, +0x24 mesh.
   Feet at 1.8 = floor level (crate bottom) from the side; 2.1 goes into the floor.
   RUGRATS_STUSHIN=<factor>, RUGRATS_STUTHIGH=<factor> (1 = off). */
#define STU_SHIN 1.8
#define STU_THIGH 1.35
/* Hips / shorts (bone 0) deeper front to back (local z x STU_HIPS, same GTE column trick), 2026-11-28, user (camera
   above and behind his right): "Stu's right cheek has disappeared". From above the jacket hem (pushed back by the
   20 degree waist lean) hid the right half of his seat; 1.2+ shows it past the hem, 1.3 used. Local x = width, y =
   height. RUGRATS_STUHIPS=<col>,<factor> (test; factor 1 = off). */
#define STU_HIPS 1.3
static double stu_leg_k(int thigh) {
    static double k[2] = { -1, -1 };
    if (k[thigh] < 0) {
        const char *e = getenv(thigh ? "RUGRATS_STUTHIGH" : "RUGRATS_STUSHIN");
        k[thigh] = e ? atof(e) : thigh ? STU_THIGH : STU_SHIN;
        if (k[thigh] < 0.5 || k[thigh] > 3.0) k[thigh] = 1.0;
    }
    return k[thigh];
}
static int stu_str_on;
static uint32_t stu_hip_mesh;   /* hips / shorts mesh (bone 0) */
static uint32_t stu_str_addr[4], stu_str_save[4];
void hooks_stu_stretch(uint32_t obj, int on) {
    if (!on) {
        if (stu_str_on) for (int f = 0; f < 4; f++) mem_w32(stu_str_addr[f], stu_str_save[f]);
        stu_str_on = 0;
        return;
    }
    stu_str_on = 0;
    if ((stu_leg_k(0) == 1.0 && stu_leg_k(1) == 1.0) || !obj || obj != pa_stu.obj || mem_r32(0x800C5678u) != 1 ||
        hooks_cutscene_running()) return;
    const uint32_t skel = mem_r32(obj + 0x154);
    if (!skel) return;
    static const uint8_t cb[4] = { 2, 6, 3, 7 };   /* knees (thigh length), feet (shin length) */
    for (int f = 0; f < 4; f++) {
        const uint32_t sl = mem_r8(skel + 0x14 + cb[f]);
        if (sl == 0xff) return;
        stu_str_addr[f] = skel + 0x34 + sl * 40u + 0x18;   /* offset y */
    }
    for (int f = 0; f < 4; f++) {
        stu_str_save[f] = mem_r32(stu_str_addr[f]);
        mem_w32(stu_str_addr[f], (uint32_t)(int32_t)lround((int32_t)stu_str_save[f] * stu_leg_k(f < 2)));
    }
    stu_str_on = 1;
    { const uint32_t sl = mem_r8(skel + 0x14); stu_hip_mesh = sl == 0xff ? 0 : mem_r32(skel + 0x34 + sl * 40u + 0x24); }
}
int hooks_stu_shin(uint32_t mesh, double *k, int *col) {   /* rt_hook_80010000: a leg mesh of Stu while drawn stretched */
    if (!stu_str_on || !mesh) return 0;
    *col = 1;
    {   static int hc = -2; static double hk = 1;
        if (hc == -2) { const char *e = getenv("RUGRATS_STUHIPS"); hc = 2; hk = STU_HIPS; if (e) sscanf(e, "%d,%lf", &hc, &hk); }
        if (hc >= 0 && hc < 3 && hk != 1.0 && mesh == stu_hip_mesh) { *col = hc; *k = hk; return 1; } }
    if (mesh == pa_stu.low[0] || mesh == pa_stu.low[3]) { *k = stu_leg_k(1); return *k != 1.0; }
    if (mesh == pa_stu.low[1] || mesh == pa_stu.low[4]) { *k = stu_leg_k(0); return *k != 1.0; }
    return 0;
}
uint32_t hooks_stu_bone_mesh(int bone) {   /* debug: mesh of one of Stu's skeleton bones (0 = none) */
    const uint32_t skel = pa_stu.obj ? mem_r32(pa_stu.obj + 0x154) : 0;
    if (!skel || bone < 0 || bone > 23) return 0;
    const uint32_t sl = mem_r8(skel + 0x14 + (uint32_t)bone);
    return sl == 0xff ? 0 : mem_r32(skel + 0x34 + sl * 40u + 0x24);
}
uint32_t gpa_obj_set(uint32_t o) { return gpa_obj = o; }
int hooks_posed_obj(uint32_t obj) {   /* dcls_run: draw this character's faces as a still prop's */
    static int on = -1;
    if (on < 0) { const char *e = getenv("RUGRATS_POSEDSORT"); on = e ? atoi(e) != 0 : 1; }
    if (!on || !obj || mem_r32(0x800C5678u) != 1 || hooks_cutscene_running()) return 0;
    /* Angelica shares DiDi's id: the backyard and the kitchen are never drawn together closely enough to matter, and
       4090..4095 are all taken (the hash keeps below). */
    /* The twins share Stu's (basement) and Grandpa's (living room): never drawn near them. */
    /* Chuckie (and Susie, drawn with his object) share it too: the kitchen and Angelica's tree are far off. */
    return obj == pa_stu.obj || obj == pa_phil.obj ? 1 : obj == pa_didi.obj || obj == pa_angel.obj || obj == pa_chuckie.obj ? 2 :
           obj == gpa_obj || obj == pa_lil.obj ? 3 : 0;   /* -> model id 4092 + n */
}
void hooks_didi_state(StateIO *s) { ST(s, pa_didi.ticks); ST(s, pa_stu.ticks); ST(s, pa_angel.ticks); ST(s, pa_phil.ticks); ST(s, pa_lil.ticks);
                                    ST(s, pa_chuckie.ticks); ST(s, pa_susie.ticks); ST(s, kb_ticks); }
