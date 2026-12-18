"""
KxWatch Simple Top-Open Box Enclosure Generator (3-Part Easy-Build Edition)
===========================================================================
Engine: Build123d / OpenCASCADE B-Rep kernel
Target Process: BOTH SLA/DLP Resin AND FDM (PLA / PETG / ABS) — generous
                0.25 mm clearances, 1.80 mm walls, flat build surfaces!

Why this "Simple Box" version is the easiest to print, assemble & service:
  - Only 3 printable parts (NO tiny 0.03 g PowerSlider cap to lose/jam!):
      1. KxWatch_Simple_Base       (Open-top tub + 22 mm lugs + sensBoard pins
                                    + Buzzer cradle + Battery corner stops + 4 MB ledges)
      2. KxWatch_Simple_Lid        (Top display bezel frame + 4 top-down M2 screw holes
                                    + 4 gentle mainBoard hold-down stops)
      3. KxWatch_Simple_SideButton (Drops straight from TOP into open-top U-slot at 3h)
  - 100% Straight Top-Down Drop-In Assembly ("stack like Lego"):
      sensBoard -> Battery + Buzzer -> drop mainBoard straight down (USB-C & SK12D07
      slide straight into open-top U-slots!) -> drop SideButton -> close Lid + 4x M2 screws!
  - Smooth screw-free wrist bottom (all 4 M2 screws fasten from the TOP bezel corners).
  - 10-second maintenance: undo 4 top M2 screws, lift Lid, and the entire mainBoard,
    FPC cables, Battery, and Buzzer are immediately exposed!

Coordinate Frame (Watch Reference — identical to real mainBoard & sensBoard STEP):
  +X = 3 o'clock (right, SideButton & Buzzer vents)
  -X = 9 o'clock (left)
  +Y = 12 o'clock (top, ESP32 antenna & top 22 mm lugs)
  -Y = 6 o'clock (bottom, USB-C, direct-access SK12D07 recess & bottom 22 mm lugs)
  +Z = UP toward Display 2.5D glass
  -Z = DOWN toward Wrist Skin
"""

import os
from pathlib import Path
from build123d import *

# =============================================================================
# 1. PARAMETRIC DIMENSIONS (All in mm — SLA & FDM friendly)
# =============================================================================
FIT_CLEAR = 0.25          # Generous clearance (works on both SLA Resin and 0.4mm FDM)

# Outer Simple Rounded-Box Body
BODY_W = 44.40            # X width (X in [-22.20, +22.20])
BODY_L = 55.00            # Y length (Y in [-27.50, +27.50])
BODY_R = 6.00             # Clean rounded corners
WALL_T = 1.80             # Robust 1.80 mm side wall (strong for SLA and FDM)
INNER_W = BODY_W - 2 * WALL_T   # 40.80 mm (X in [-20.40, +20.40])
INNER_L = BODY_L - 2 * WALL_T   # 51.40 mm (Y in [-25.70, +25.70])
INNER_R = BODY_R - WALL_T       # 4.20 mm

# Vertical Z Stackup (matched 1:1 to real mainBoard_placed.step & sensBoard_placed.step)
Z_BACK_OUT   = -4.40      # Flat outer wrist bottom
Z_DOME_OUT   = -5.75      # Flat-bottomed raised optical sensor pad (+1.35 mm, clears MAX30102 Z=-5.19)
Z_SENS_BOT   = -2.70      # sensBoard PCB bottom face
Z_SENS_TOP   = -1.41      # sensBoard PCB top face (D1 top = +0.96)
Z_BAT_BOT    = +1.25      # Battery & Buzzer floor
Z_BAT_TOP    = +7.65      # Battery top cavity (fits 602728 6.0mm or 502728 5.0mm + foam)
Z_MB_BOT     = +11.15     # mainBoard PCB bottom face (ESP32 shield bottom = +7.90)
Z_MB_TOP     = +12.74     # mainBoard PCB top face (S4 top = +15.15, MB[102] top = +14.49)
Z_SPLIT      = +14.65     # Parting plane between Base (Z <= +14.65) and Lid (Z >= +14.65)
Z_DISP_BOT   = +15.65     # P169H002-CTP display seating shelf (1.00 mm solid Lid deck)
Z_BEZEL_TOP  = +19.05     # Lid top rim (2.5D glass top at +19.26 crowns +0.21 mm)

# Display Module: P169H002-CTP (33.13 x 41.13 x 3.61 mm, R5.0)
DISP_W = 33.13
DISP_L = 41.13
DISP_T = 3.61
DISP_R = 5.00
DISP_POCKET_W = DISP_W + 2 * FIT_CLEAR      # 33.63 mm
DISP_POCKET_L = DISP_L + 2 * FIT_CLEAR      # 41.63 mm
DISP_POCKET_R = DISP_R + FIT_CLEAR          # 5.25 mm
DISP_SHELF_LIP = 1.60
DISP_WIN_W = DISP_POCKET_W - 2 * DISP_SHELF_LIP  # 30.43 mm
DISP_WIN_L = DISP_POCKET_L - 2 * DISP_SHELF_LIP  # 38.43 mm

# 22 mm Quick-Release Spring Bar Lugs (integrated low on Simple_Base at 12h & 6h)
STRAP_W = 22.00
LUG_GAP = STRAP_W + 0.50          # 22.50 mm inner gap
LUG_HORN_W = 4.80
LUG_X_IN = LUG_GAP / 2.0          # 11.25 mm
LUG_Y_PIN = BODY_L / 2.0 + 2.75   # 30.25 mm (2.75 mm strap clearance)
LUG_Y_TIP = LUG_Y_PIN + 2.05      # 32.30 mm (lug-to-lug = 64.6 mm)
LUG_Z_PIN = +1.00                 # Low toward wrist, well below 6h USB-C & SK12D07
LUG_PIN_D = 1.40
LUG_PIN_DEPTH = 2.50

# Real PCB Feature Coordinates (same Watch Frame as mainBoard_placed & sensBoard_placed)
MB_SHIFT_Y = -0.90
MB_RAW_Y_CTR = 46.075 - MB_SHIFT_Y
USBC_X = -1.21
USBC_Z = Z_MB_BOT - 1.105         # +10.045 mm
S4_X = +13.99
S4_Y = -0.285 + MB_SHIFT_Y        # -1.185 mm
S4_Z_TOP = Z_MB_BOT + 4.00        # +15.15 mm

# SK12D07 horizontal slide switch on 6h wall (direct fingertip access — no tiny PowerSlider!)
S1_X = -13.17
S1_Y_FRONT = 25.70 - MB_RAW_Y_CTR # -21.275 mm
S1_Y_CTR   = 27.90 - MB_RAW_Y_CTR # -19.075 mm
S1_BODY_W, S1_BODY_D, S1_BODY_H = 8.70, 4.40, 4.50
S1_ACT_Z   = Z_MB_BOT - 2.25      # +8.90 mm
S1_ACT_LEN = 3.50

S2_X, S2_Y = -16.76, +13.775 + MB_SHIFT_Y
S3_X, S3_Y = +16.89, +13.425 + MB_SHIFT_Y

# sensBoard coordinates
SB_RAW_X_CTR, SB_RAW_Y_CTR = 17.020, 16.955
SB_OFFSET_X, SB_OFFSET_Y = 0.00, +1.80
SB_HOLES = [
    (-14.02, SB_OFFSET_Y - 13.90),
    (+13.98, SB_OFFSET_Y - 13.95),
    (-13.97, SB_OFFSET_Y + 13.97),
    (+13.97, SB_OFFSET_Y + 14.02),
]
PPG_X = (16.87 - SB_RAW_X_CTR) + SB_OFFSET_X    # -0.15 mm
PPG_Y = (17.13 - SB_RAW_Y_CTR) + SB_OFFSET_Y    # +1.975 mm
PPG_WIN_W, PPG_WIN_L = 4.60, 7.00
PPG_MICA_W, PPG_MICA_L, PPG_MICA_DEPTH = 7.60, 10.00, 0.50

TMP_X = (17.01 - SB_RAW_X_CTR) + SB_OFFSET_X    # -0.01 mm
TMP_Y = (3.57  - SB_RAW_Y_CTR) + SB_OFFSET_Y    # -11.585 mm
TMP_HOLE_D, TMP_STEP_D, TMP_STEP_DEPTH = 5.00, 6.60, 0.50

# Battery 602728 / 502728 & Buzzer Ø9x4.5 mm
BAT_W, BAT_L, BAT_T = 28.00, 27.00, 6.00
BAT_X, BAT_Y = +0.50, +4.20
BUZ_D, BUZ_H = 9.40, 4.70
BUZ_X, BUZ_Y = +13.60, -16.80

# 4x M2x6 / M2x8 / M2x10 Countersunk Top-Down Lid Screws
# All 4 bosses sit 100% OUTSIDE mainBoard, sensBoard, Display, Battery, Buzzer, USB-C & SK12D07!
SCREW_POS = [
    (-17.80, +23.20),
    (+17.80, +23.20),
    (-8.80,  -24.30),
    (+8.80,  -24.30),
]
M2_PILOT_D = 1.75                 # Self-tapping M2 pilot bore in Base bosses
M2_CLEAR_D = 2.30                 # Through-clearance in Lid
M2_CSK_D   = 4.10                 # DIN 965 M2 countersunk head (Ø3.8 mm)
M2_BOSS_D  = 4.60                 # Full-height boss diameter in Base

# 3 o'clock Top-Drop Side Button (sits in open-top U-slot of Base, trapped by Lid!)
BTN_Y = S4_Y                      # -1.185 mm
BTN_Z = Z_MB_BOT + 1.65           # +12.80 mm centerline (cap Z=[11.20..14.40], clears Lid Z=+14.65 by 0.25 mm!)
BTN_CAP_L = 11.00
BTN_CAP_H = 3.20                  # Fits cleanly inside Base U-slot Z=[10.95..14.65]
BTN_PROTRUDE = 1.50


def build_simple_base() -> Part:
    """Part 1: Open-Top Simple Watch Box Base (Z = -5.75 .. +14.65 mm) with 22 mm lugs,
    sealed sensor bottom, Buzzer cradle, Battery corner stops, 4 mainBoard ledges,
    4 full-height M2 corner pillars, and open-top U-slots for USB-C, SK12D07 & SideButton."""
    with BuildPart() as bp:
        # 1. Clean vertical box shell from Z_BACK_OUT (-4.40) to Z_SPLIT (+14.65)
        with BuildSketch(Plane.XY.offset(Z_BACK_OUT)) as body_sk:
            RectangleRounded(BODY_W, BODY_L, BODY_R)
        extrude(amount=Z_SPLIT - Z_BACK_OUT)

        # Raised flat-bottom optical sensor pad (+1.35 mm down to Z_DOME_OUT = -5.75) using analytic Cone
        with Locations((0.0, +1.5, Z_DOME_OUT)):
            Cone(
                bottom_radius=12.2,
                top_radius=14.8,
                height=(Z_BACK_OUT + 0.15) - Z_DOME_OUT,
                align=(Align.CENTER, Align.CENTER, Align.MIN),
            )

        # 2. Integrated 22 mm Quick-Release Strap Lugs (4 sturdy rectangular-rounded horns at 12h & 6h)
        for sy in (-1, 1):
            for sx in (-1, 1):
                x_mid = sx * (LUG_X_IN + LUG_HORN_W / 2.0)
                y_root = sy * (BODY_L / 2.0 - 3.5)
                y_edge = sy * (BODY_L / 2.0 - 0.1)
                y_pin  = sy * LUG_Y_PIN
                y_tip  = sy * LUG_Y_TIP
                with BuildSketch(Plane.YZ.offset(x_mid - LUG_HORN_W / 2.0)) as lug_sk:
                    pts = [
                        (y_root, -2.0),
                        (y_edge, -2.0),
                        (y_pin,  LUG_Z_PIN - 2.2),
                        (y_tip,  LUG_Z_PIN - 1.6),
                        (y_tip,  LUG_Z_PIN + 1.6),
                        (y_pin,  LUG_Z_PIN + 2.3),
                        (y_edge, +4.2),   # Stays well below 6h SK12D07 & USB-C cutouts!
                        (y_root, +4.2),
                    ]
                    if sy < 0:
                        pts = list(reversed(pts))
                    with BuildLine():
                        Polyline(*pts, close=True)
                    make_face()
                    tip_verts = [v for v in lug_sk.vertices() if abs(v.X - y_tip) < 0.2]
                    fillet(tip_verts, radius=1.2)
                extrude(amount=LUG_HORN_W)

        # 3. Hollow out main open-top electronics cavity (Z_SENS_BOT = -2.70 straight up to Z_SPLIT)
        with BuildSketch(Plane.XY.offset(Z_SENS_BOT)) as cav_sk:
            RectangleRounded(INNER_W, INNER_L, INNER_R)
        extrude(amount=(Z_SPLIT - Z_SENS_BOT) + 1.0, mode=Mode.SUBTRACT)

        # 3b. Top perimeter rabbet step for Lid alignment lip (1.0 mm deep at Z = Z_SPLIT-1.0 .. Z_SPLIT)
        with BuildSketch(Plane.XY.offset(Z_SPLIT - 1.0)) as rab_sk:
            RectangleRounded(INNER_W + 1.4, INNER_L + 1.4, INNER_R + 0.7)
        extrude(amount=2.0, mode=Mode.SUBTRACT)

        # 4. Sensor Bottom Pockets (under sensBoard at Z < -2.70)
        # 4a. MAX30102 module pocket inside sensor pad (21.6 x 16.6 mm down to Z_DOME_OUT + 0.45 = -5.30)
        with BuildSketch(Plane.XY.offset(Z_SENS_BOT + 0.2)) as u1_sk:
            with Locations((PPG_X, PPG_Y)):
                RectangleRounded(21.6, 16.6, 1.5)
        extrude(amount=-(Z_SENS_BOT + 0.2 - (Z_DOME_OUT + 0.45)), mode=Mode.SUBTRACT)

        # 4b. Relief under sensBoard J2/J3 trimmed solder stubs (+X side)
        with BuildSketch(Plane.XY.offset(Z_SENS_BOT + 0.2)) as stub_sk:
            with Locations((+13.6, SB_OFFSET_Y + 3.6)):
                RectangleRounded(6.6, 16.0, 1.2)
        extrude(amount=-1.1, mode=Mode.SUBTRACT)

        # 4c. Relief under 2x bottom-side SMD passives on sensBoard (SB[140..145])
        with BuildSketch(Plane.XY.offset(Z_SENS_BOT + 0.2)) as smd_sk:
            with Locations((+2.65, +13.25)):
                RectangleRounded(3.2, 4.4, 0.8)
        extrude(amount=-1.25, mode=Mode.SUBTRACT)

        # 5. ADD INTERNAL STRUCTURAL FEATURES (all bottom-up from floor — zero overhang printing!)
        # 5a. 4x sensBoard Locating Pins (Ø1.60 mm)
        for hx, hy in SB_HOLES:
            with BuildSketch(Plane.XY.offset(Z_SENS_BOT)) as pin_sk:
                with Locations((hx, hy)):
                    Circle(0.80)
            extrude(amount=1.60)

        # 5b. 4x Full-Height M2 Screw Bosses rising from floor (-2.70) up to Z_SPLIT (+14.65)
        for sx, sy in SCREW_POS:
            with BuildSketch(Plane.XY.offset(Z_SENS_BOT)) as b_sk:
                with Locations((sx, sy)):
                    Circle(M2_BOSS_D / 2.0)
            extrude(amount=Z_SPLIT - Z_SENS_BOT)
            # Tie solidly to nearest inner wall (stop 1.05 mm below Z_SPLIT to stay clear of Lid alignment lip!)
            wx = (INNER_W / 2.0 + 0.5) * (1 if sx > 0 else -1)
            wy = (INNER_L / 2.0 + 0.5) * (1 if sy > 0 else -1)
            with BuildSketch(Plane.XY.offset(Z_SENS_BOT)) as rib_sk:
                if sy > 0:
                    with Locations(((sx + wx) / 2.0, sy)):
                        Rectangle(abs(wx - sx), 1.8)
                with Locations((sx, (sy + wy) / 2.0)):
                    Rectangle(1.8, abs(wy - sy))
            extrude(amount=(Z_SPLIT - 1.05) - Z_SENS_BOT)

        # 5c. 4x Sturdy mainBoard Support Ledges rising from floor (-2.70) to Z_MB_BOT (+11.15)
        # Because Base is OPEN AT THE TOP, mainBoard drops straight down onto these 4 solid ledges!
        # Placed in the 4 verified 0-collision vertical corridors outside sensBoard & Battery:
        mb_ledges = [
            (-19.00, +2.90, 3.00, 3.80),   # X[-20.50, -17.50], Y[+1.00, +4.80]
            (-19.00, -7.75, 3.00, 4.50),   # X[-20.50, -17.50], Y[-10.00, -5.50]
            (+19.00, +8.30, 3.00, 3.00),   # X[+17.50, +20.50], Y[+6.80, +9.80]
            (+19.00, -10.10, 3.00, 2.40),  # X[+17.50, +20.50], Y[-11.30, -8.90]
        ]
        for lx, ly, lw, ll in mb_ledges:
            with BuildSketch(Plane.XY.offset(Z_SENS_BOT)) as ld_sk:
                with Locations((lx, ly)):
                    Rectangle(lw, ll)
            extrude(amount=Z_MB_BOT - Z_SENS_BOT)
            # Side X-locating wall lip beside PCB edge (inner face at ±18.72, +0.25 mm clear per side!)
            gx = -19.61 if lx < 0 else +19.61  # width 1.78 -> X in [±18.72, ±20.50]
            with BuildSketch(Plane.XY.offset(Z_MB_BOT)) as gd_sk:
                with Locations((gx, ly)):
                    Rectangle(1.78, ll)
            extrude(amount=Z_MB_TOP - Z_MB_BOT)

        # 5d. Buzzer Retention Cradle (pedestal strictly Y <= -15.65 to clear sensBoard)
        buz_r_out = BUZ_D / 2.0 + 1.00
        with BuildSketch(Plane.XY.offset(Z_SENS_BOT)) as buz_ped_sk:
            with Locations((BUZ_X, BUZ_Y)):
                Circle(buz_r_out)
            with Locations((BUZ_X, -20.65)):
                Rectangle(14.0, 10.0, mode=Mode.INTERSECT)
            with Locations((0, 0)):
                RectangleRounded(INNER_W + 0.6, INNER_L + 0.6, INNER_R + 0.3, mode=Mode.INTERSECT)
            with Locations((+8.80, -24.30)):
                Circle(M2_BOSS_D / 2.0 + 0.5, mode=Mode.SUBTRACT)
        extrude(amount=Z_BAT_BOT - Z_SENS_BOT)

        with BuildSketch(Plane.XY.offset(0.50)) as buz_sh_sk:
            with Locations((BUZ_X, BUZ_Y)):
                Circle(buz_r_out)
            with Locations((0, 0)):
                RectangleRounded(INNER_W + 0.6, INNER_L + 0.6, INNER_R + 0.3, mode=Mode.INTERSECT)
            with Locations((+8.80, -24.30)):
                Circle(M2_BOSS_D / 2.0 + 0.5, mode=Mode.SUBTRACT)
        extrude(amount=Z_BAT_BOT - 0.50)

        with BuildSketch(Plane.XY.offset(Z_BAT_BOT)) as buz_ring_sk:
            with Locations((BUZ_X, BUZ_Y)):
                Circle(buz_r_out)
            with Locations((BUZ_X, BUZ_Y)):
                Circle(BUZ_D / 2.0, mode=Mode.SUBTRACT)
            with Locations((BUZ_X - 4.0, BUZ_Y + 3.4)):
                Rectangle(4.0, 4.0, mode=Mode.SUBTRACT)
            with Locations((BUZ_X + 5.2, BUZ_Y)):
                Rectangle(3.0, 4.4, mode=Mode.SUBTRACT)
            with Locations((0, 0)):
                RectangleRounded(INNER_W + 0.6, INNER_L + 0.6, INNER_R + 0.3, mode=Mode.INTERSECT)
            with Locations((+8.80, -24.30)):
                Circle(M2_BOSS_D / 2.0 + 0.5, mode=Mode.SUBTRACT)
        extrude(amount=BUZ_H)

        # 5e. Side-Button Guide Boss on +X inner wall (Z = 10.6 .. Z_SPLIT - 1.0)
        with BuildSketch(Plane.XY.offset(10.60)) as bguide_sk:
            with Locations((INNER_W / 2.0 - 0.6, BTN_Y)):
                Rectangle(2.0, BTN_CAP_L + 3.6)
        extrude(amount=(Z_SPLIT - 1.0) - 10.60)

        # 6. SUBTRACT ALL CUTOUTS, WINDOWS & OPEN-TOP U-SLOTS
        # 6a. 4x M2 Pilot Holes in Top of Full-Height Bosses (8.0 mm deep -> fits M2x6, M2x8 or M2x10!)
        for sx, sy in SCREW_POS:
            with BuildSketch(Plane.XY.offset(Z_SPLIT + 0.5)) as h_sk:
                with Locations((sx, sy)):
                    Circle(M2_PILOT_D / 2.0)
            extrude(amount=-8.5, mode=Mode.SUBTRACT)

        # 6b. 4x Quick-Release 22 mm Spring Bar Pin Holes
        for sy in (-1, 1):
            for sx in (-1, 1):
                x_start = sx * (LUG_X_IN - 0.2)
                with BuildSketch(Plane.YZ.offset(x_start)) as pin_sk:
                    with Locations((sy * LUG_Y_PIN, LUG_Z_PIN)):
                        Circle(LUG_PIN_D / 2.0)
                extrude(amount=sx * (LUG_PIN_DEPTH + 0.2), mode=Mode.SUBTRACT)

        # 6c. Open-Top USB-C U-Slot on 6h wall (-Y) so mainBoard drops straight down!
        usbc_plane = Plane(origin=(0.0, -BODY_L / 2.0 - 1.0, 0.0), x_dir=(-1, 0, 0), z_dir=(0, 1, 0))
        with BuildSketch(usbc_plane) as usbc_sk:
            with Locations((-USBC_X, (7.60 + Z_SPLIT + 1.0) / 2.0)):
                RectangleRounded(10.40, (Z_SPLIT + 1.0) - 7.60, 1.8)
        extrude(amount=WALL_T + 3.5, mode=Mode.SUBTRACT)

        # Outer USB-C plug overmold chamfer recess
        usbc_rec_plane = Plane(origin=(0.0, -BODY_L / 2.0 - 0.5, 0.0), x_dir=(-1, 0, 0), z_dir=(0, 1, 0))
        with BuildSketch(usbc_rec_plane) as usbc_rec_sk:
            with Locations((-USBC_X, USBC_Z)):
                RectangleRounded(12.80, 7.20, 2.2)
        extrude(amount=1.2, mode=Mode.SUBTRACT)

        # 6d. Open-Top Direct-Access Fingertip Window for SK12D07 Power Switch on 6h wall (-Y)
        # No fragile 0.03 g PowerSlider cap needed: drop mainBoard straight down & slide SK12D07 directly!
        with BuildSketch(usbc_plane) as s1_u_sk:
            with Locations((-S1_X, (6.50 + Z_SPLIT + 1.0) / 2.0)):
                RectangleRounded(8.60, (Z_SPLIT + 1.0) - 6.50, 1.5)
        extrude(amount=WALL_T + 3.5, mode=Mode.SUBTRACT)

        # Wide finger-access pocket on outer 6h wall around SK12D07
        with BuildSketch(usbc_rec_plane) as s1_f_sk:
            with Locations((-S1_X, S1_ACT_Z)):
                RectangleRounded(11.60, 6.40, 2.0)
        extrude(amount=1.4, mode=Mode.SUBTRACT)

        # 6e. Open-Top Side-Button U-Slot on 3h wall (+X) so Simple_SideButton drops straight from TOP!
        with BuildSketch(Plane.YZ.offset(BODY_W / 2.0 + 1.0)) as btn_u_sk:
            with Locations((BTN_Y, (10.95 + Z_SPLIT + 1.0) / 2.0)):
                RectangleRounded(BTN_CAP_L + 2 * FIT_CLEAR, (Z_SPLIT + 1.0) - 10.95, 1.4)
        extrude(amount=-(WALL_T + 4.0), mode=Mode.SUBTRACT)

        # Inner flange pocket (open at top Z_SPLIT so button drops straight down!)
        with BuildSketch(Plane.YZ.offset(INNER_W / 2.0 - 2.0)) as btn_fl_sk:
            with Locations((BTN_Y, (10.50 + Z_SPLIT + 1.0) / 2.0)):
                RectangleRounded(BTN_CAP_L + 3.0, (Z_SPLIT + 1.0) - 10.50, 1.6)
        extrude(amount=2.5, mode=Mode.SUBTRACT)

        # 6f. Buzzer 3x Sound Micro-Vents on lower-right wall (+X)
        for dz in (-1.3, 0.0, +1.3):
            with BuildSketch(Plane.YZ.offset(BODY_W / 2.0 + 1.0)) as vent_sk:
                with Locations((BUZ_Y, Z_BAT_BOT + BUZ_H / 2.0 + dz)):
                    RectangleRounded(4.6, 0.75, 0.35)
            extrude(amount=-(WALL_T + 3.0), mode=Mode.SUBTRACT)

        # 6g. Bottom Sensor Windows & Pinholes (MAX30102, TMP117, S2/S3)
        with BuildSketch(Plane.XY.offset(Z_DOME_OUT - 1.0)) as ppg_sk:
            with Locations((PPG_X, PPG_Y)):
                RectangleRounded(PPG_WIN_W, PPG_WIN_L, 1.0)
        extrude(amount=3.5, mode=Mode.SUBTRACT)

        with BuildSketch(Plane.XY.offset(Z_DOME_OUT - 0.1)) as mica_sk:
            with Locations((PPG_X, PPG_Y)):
                RectangleRounded(PPG_MICA_W, PPG_MICA_L, 1.5)
        extrude(amount=PPG_MICA_DEPTH + 0.1, mode=Mode.SUBTRACT)

        with BuildSketch(Plane.XY.offset(Z_DOME_OUT - 1.0)) as tmp_sk:
            with Locations((TMP_X, TMP_Y)):
                Circle(TMP_HOLE_D / 2.0)
        extrude(amount=5.0, mode=Mode.SUBTRACT)

        with BuildSketch(Plane.XY.offset(Z_BACK_OUT - 0.1)) as tmp_st_sk:
            with Locations((TMP_X, TMP_Y)):
                Circle(TMP_STEP_D / 2.0)
        extrude(amount=TMP_STEP_DEPTH + 0.1, mode=Mode.SUBTRACT)

        for px, py in ((S2_X, S2_Y), (S3_X, S3_Y)):
            with BuildSketch(Plane.XY.offset(Z_BACK_OUT - 1.0)) as ph_sk:
                with Locations((px, py)):
                    Circle(0.80)
            extrude(amount=5.0, mode=Mode.SUBTRACT)

    return bp.part


def build_simple_lid() -> Part:
    """Part 2: Top Display Bezel Lid (Z = +14.65 .. +19.05 mm) with P169H002-CTP pocket,
    4 top-down M2 countersunk screw holes, perimeter alignment lip, and 4 gentle mainBoard
    hold-down stops so closing the Lid locks everything in place."""
    with BuildPart() as bp:
        # 1. Clean chamfered top lid shell (Z_SPLIT = +14.65 -> Z_BEZEL_TOP = +19.05)
        f_bot = rounded_rect_face(BODY_W, BODY_L, BODY_R).moved(Location((0, 0, Z_SPLIT)))
        f_mid = rounded_rect_face(BODY_W, BODY_L, BODY_R).moved(Location((0, 0, Z_BEZEL_TOP - 1.4)))
        f_top = rounded_rect_face(BODY_W - 2.0, BODY_L - 2.0, BODY_R - 1.0).moved(Location((0, 0, Z_BEZEL_TOP)))
        loft([f_bot, f_mid])
        loft([f_mid, f_top])

        # 2. Downward perimeter alignment lip stepping 0.85 mm into Base rabbet (Z = Z_SPLIT-0.85 .. Z_SPLIT)
        # Notched cleanly around the 4 screw bosses, USB-C, SK12D07 & SideButton U-slots!
        with BuildSketch(Plane.XY.offset(Z_SPLIT - 0.85)) as lip_sk:
            RectangleRounded(INNER_W + 0.9, INNER_L + 0.9, INNER_R + 0.45)
            RectangleRounded(INNER_W - 0.3, INNER_L - 0.3, INNER_R - 0.15, mode=Mode.SUBTRACT)
            # Clear 4 screw bosses
            for sx, sy in SCREW_POS:
                with Locations((sx, sy)):
                    Circle(M2_BOSS_D / 2.0 + 0.45, mode=Mode.SUBTRACT)
            # Clear 6h USB-C & SK12D07 U-slots
            with Locations((USBC_X, -BODY_L / 2.0 + 1.5)):
                Rectangle(11.4, 5.0, mode=Mode.SUBTRACT)
            with Locations((S1_X, -BODY_L / 2.0 + 1.5)):
                Rectangle(9.6, 5.0, mode=Mode.SUBTRACT)
            # Clear 3h SideButton U-slot
            with Locations((BODY_W / 2.0 - 1.5, BTN_Y)):
                Rectangle(5.0, BTN_CAP_L + 4.0, mode=Mode.SUBTRACT)
        extrude(amount=0.90)

        # 3. 4x Gentle mainBoard Hold-Down Stops hanging down from Lid underside to Z_MB_TOP + 0.10 (+12.84)
        # Placed in the 4 verified 0-collision top PCB zones!
        hold_downs = [
            (-17.80, +11.0, 2.20, 5.0),   # TL: X[-18.90, -16.70], Y[+8.5, +13.5]
            (-17.80,  -1.0, 2.20, 4.4),   # ML: X[-18.90, -16.70], Y[-3.2, +1.2]
            (+17.80, +11.0, 2.20, 5.0),   # TR: X[+16.70, +18.90], Y[+8.5, +13.5]
            (+17.80, -12.0, 2.20, 5.0),   # BR: X[+16.70, +18.90], Y[-14.5, -9.5]
        ]
        z_hd_bot = Z_MB_TOP + 0.10        # +12.84 mm (0.10 mm squeeze margin above PCB)
        for hx, hy, hw, hl in hold_downs:
            with BuildSketch(Plane.XY.offset(z_hd_bot)) as hd_sk:
                with Locations((hx, hy)):
                    Rectangle(hw, hl)
            extrude(amount=(Z_SPLIT + 0.30) - z_hd_bot)

        # 4. Cut Display Pocket (Z_DISP_BOT = +15.65 up through top) & Center FPC Window
        with BuildSketch(Plane.XY.offset(Z_DISP_BOT)) as disp_sk:
            RectangleRounded(DISP_POCKET_W, DISP_POCKET_L, DISP_POCKET_R)
        extrude(amount=(Z_BEZEL_TOP - Z_DISP_BOT) + 2.0, mode=Mode.SUBTRACT)

        with BuildSketch(Plane.XY.offset(Z_SPLIT - 1.0)) as win_sk:
            RectangleRounded(DISP_WIN_W, DISP_WIN_L, DISP_POCKET_R - DISP_SHELF_LIP)
        extrude(amount=(Z_BEZEL_TOP - Z_SPLIT) + 3.0, mode=Mode.SUBTRACT)

        # 4b. Local relief recess on Lid underside for S4 (HOTKEY) & SideButton wedge arm (+X side)
        with BuildSketch(Plane.XY.offset(Z_SPLIT - 0.2)) as s4_rel_sk:
            with Locations((16.2, S4_Y)):
                Rectangle(8.0, 6.4)
        extrude(amount=(Z_DISP_BOT - Z_SPLIT) + 0.2, mode=Mode.SUBTRACT)

        # 5. 4x Top-Down M2 Countersunk Screw Holes (flush in top bezel corners!)
        for sx, sy in SCREW_POS:
            with BuildSketch(Plane.XY.offset(Z_SPLIT - 1.0)) as sc_sk:
                with Locations((sx, sy)):
                    Circle(M2_CLEAR_D / 2.0)
            extrude(amount=(Z_BEZEL_TOP - Z_SPLIT) + 3.0, mode=Mode.SUBTRACT)

            # 90° Countersink cone from Z_BEZEL_TOP downward
            with Locations((sx, sy, Z_BEZEL_TOP)):
                Cone(bottom_radius=M2_CLEAR_D / 2.0, top_radius=M2_CSK_D / 2.0,
                     height=1.1, align=(Align.CENTER, Align.CENTER, Align.MAX),
                     mode=Mode.SUBTRACT)

    return bp.part


def build_simple_side_button() -> Part:
    """Part 3: Drop-In 3 o'clock Pill Side Button (drops straight from TOP into Base U-slot,
    trapped cleanly by Lid; sturdy 30° L-wedge presses S4 HOTKEY)."""
    with BuildPart() as bp:
        x_in_wall = INNER_W / 2.0               # +20.40 mm
        x_out_tip = BODY_W / 2.0 + BTN_PROTRUDE # +23.70 mm
        # 1. Outer pill cap
        with BuildSketch(Plane.YZ.offset(x_in_wall)) as cap_sk:
            with Locations((BTN_Y, BTN_Z)):
                RectangleRounded(BTN_CAP_L, BTN_CAP_H, BTN_CAP_H / 2.0 - 0.05)
        extrude(amount=x_out_tip - x_in_wall)

        outer_face = bp.faces().filter_by(Axis.X).sort_by(Axis.X)[-1]
        chamfer(outer_face.edges(), length=0.40)

        # 2. Inner retention flange (sits inside Base open-top pocket, Z = 10.80 .. 14.40)
        x_flange_in = x_in_wall - 1.20          # +19.20 mm
        with BuildSketch(Plane.YZ.offset(x_flange_in)) as fl_sk:
            with Locations((BTN_Y, 12.60)):
                RectangleRounded(BTN_CAP_L + 2.2, 3.60, 1.4)
        extrude(amount=1.25)

        # 3. Horizontal L-Wedge Arm reaching inward over S4 plunger (S4_X=+13.99, S4_Z_TOP=+15.15)
        arm_plane = Plane(origin=(0.0, BTN_Y + 2.0, 0.0), x_dir=(1, 0, 0), z_dir=(0, -1, 0))
        with BuildSketch(arm_plane) as arm_sk:
            pts = [
                (x_flange_in + 0.1, 13.00),
                (x_flange_in + 0.1, Z_DISP_BOT - 0.15),   # +15.50 (clears display bottom)
                (S4_X - 1.0,        Z_DISP_BOT - 0.15),
                (S4_X - 1.0,        S4_Z_TOP + 0.08),     # +15.23 (clears S4 at rest)
                (S4_X + 0.6,        S4_Z_TOP + 0.08),
                (S4_X + 1.8,        S4_Z_TOP - 0.40),     # 0.48 mm wedge cam ramp
                (x_flange_in - 1.1, S4_Z_TOP - 0.40),
                (x_flange_in - 1.1, 13.00),
            ]
            with BuildLine():
                Polyline(*pts, close=True)
            make_face()
        extrude(amount=4.0)  # 4.0 mm wide

    return bp.part


def rounded_rect_face(w: float, l: float, r: float) -> Face:
    with BuildSketch() as sk:
        RectangleRounded(w, l, r)
    return sk.face()


def build_dummy_components() -> dict:
    comps = {}
    with BuildPart() as dp:
        with BuildSketch(Plane.XY.offset(Z_DISP_BOT)):
            RectangleRounded(DISP_W, DISP_L, DISP_R)
        extrude(amount=DISP_T)
    comps["display"] = dp.part

    with BuildPart() as bat:
        with BuildSketch(Plane.XY.offset(Z_BAT_BOT + 0.05)):
            with Locations((BAT_X, BAT_Y)):
                RectangleRounded(BAT_W, BAT_L, 1.5)
        extrude(amount=BAT_T)
        with BuildSketch(Plane.XY.offset(Z_BAT_BOT + 1.00)):
            with Locations((BAT_X - BAT_W / 2.0 - 1.25, BAT_Y)):
                RectangleRounded(2.5, 22.0, 0.5)
        extrude(amount=4.0)
    comps["battery"] = bat.part

    with BuildPart() as buz:
        with BuildSketch(Plane.XY.offset(Z_BAT_BOT + 0.1)):
            with Locations((BUZ_X, BUZ_Y)):
                Circle(4.5)
        extrude(amount=4.5)
    comps["buzzer"] = buz.part

    with BuildPart() as sw:
        with BuildSketch(Plane.XY.offset(Z_MB_BOT - S1_BODY_H)):
            with Locations((S1_X, S1_Y_CTR)):
                Rectangle(S1_BODY_W, S1_BODY_D)
        extrude(amount=S1_BODY_H)
        p_act = Plane(origin=(0.0, S1_Y_FRONT, 0.0), x_dir=(-1, 0, 0), z_dir=(0, 1, 0))
        with BuildSketch(p_act):
            with Locations((-S1_X, S1_ACT_Z)):
                Rectangle(2.0, 2.0)
        extrude(amount=-S1_ACT_LEN)
    comps["sk12d07"] = sw.part
    return comps


def main():
    out_dir = Path(__file__).resolve().parent / "out"
    out_dir.mkdir(parents=True, exist_ok=True)

    print("Building Part 1: KxWatch_Simple_Base...")
    base = build_simple_base()
    print(f"  Simple_Base valid={base.is_valid}, vol={base.volume:.1f} mm^3, bbox={base.bounding_box()}")

    print("Building Part 2: KxWatch_Simple_Lid...")
    lid = build_simple_lid()
    print(f"  Simple_Lid valid={lid.is_valid}, vol={lid.volume:.1f} mm^3, bbox={lid.bounding_box()}")

    print("Building Part 3: KxWatch_Simple_SideButton...")
    sbtn = build_simple_side_button()
    print(f"  Simple_SideButton valid={sbtn.is_valid}, vol={sbtn.volume:.1f} mm^3, bbox={sbtn.bounding_box()}")

    dummies = build_dummy_components()

    parts = {
        "KxWatch_Simple_Base": base,
        "KxWatch_Simple_Lid": lid,
        "KxWatch_Simple_SideButton": sbtn,
    }
    for name, part in parts.items():
        export_step(part, str(out_dir / f"{name}.step"))
        export_stl(part, str(out_dir / f"{name}.stl"), tolerance=0.02, angular_tolerance=0.05)
        print(f"  Exported {name}.step & .stl")

    base.label = "Simple_Base_MatteDark"
    base.color = Color(0.20, 0.22, 0.25)
    lid.label = "Simple_Lid_Silver"
    lid.color = Color(0.76, 0.78, 0.81)
    sbtn.label = "Simple_SideButton_Accent"
    sbtn.color = Color(0.88, 0.42, 0.20)
    dummies["display"].label = "Display_P169H002_CTP"
    dummies["display"].color = Color(0.06, 0.08, 0.12)
    dummies["battery"].label = "Battery_LiPo_602728"
    dummies["battery"].color = Color(0.72, 0.74, 0.76)
    dummies["buzzer"].label = "Buzzer_9x4_5mm"
    dummies["buzzer"].color = Color(0.15, 0.15, 0.16)

    assy = Compound(
        label="KxWatch_Simple_Assembly",
        children=[base, lid, sbtn, dummies["display"]],
    )
    export_step(assy, str(out_dir / "KxWatch_Simple_Assembly.step"))
    try:
        export_gltf(assy, str(out_dir / "KxWatch_Simple_Preview.glb"), binary=True)
        print("  Exported KxWatch_Simple_Assembly.step & KxWatch_Simple_Preview.glb")
    except Exception as e:
        print(f"  Exported KxWatch_Simple_Assembly.step (GLB skipped: {e})")

    print("\n--- PAIRWISE INTERFERENCE CHECK (mm^3) ---")
    pairs = [
        ("Simple_Base", base, "Simple_Lid", lid),
        ("Simple_Base", base, "SideButton", sbtn),
        ("Simple_Lid", lid, "SideButton", sbtn),
        ("Simple_Base", base, "Display", dummies["display"]),
        ("Simple_Lid", lid, "Display", dummies["display"]),
        ("SideButton", sbtn, "Display", dummies["display"]),
        ("Simple_Base", base, "Battery", dummies["battery"]),
        ("Simple_Lid", lid, "Battery", dummies["battery"]),
        ("Simple_Base", base, "Buzzer", dummies["buzzer"]),
        ("Simple_Base", base, "SK12D07", dummies["sk12d07"]),
        ("Simple_Lid", lid, "SK12D07", dummies["sk12d07"]),
    ]
    for n1, s1, n2, s2 in pairs:
        inter = s1.intersect(s2)
        if inter is None:
            vol = 0.0
        elif hasattr(inter, "solids"):
            vol = sum(s.volume for s in inter.solids())
        else:
            vol = sum(s.volume for s in inter if hasattr(s, "volume"))
        status = "OK (0.00 mm^3)" if vol < 0.05 else f"COLLISION ({vol:.2f} mm^3)!"
        print(f"  {n1:12s} vs {n2:12s}: {status}")

    mb_env = os.environ.get("KX_MAINBOARD_PLACED_STEP", "")
    sb_env = os.environ.get("KX_SENSBOARD_PLACED_STEP", "")
    if mb_env and sb_env and os.path.exists(mb_env) and os.path.exists(sb_env):
        mb = import_step(mb_env)
        sb = import_step(sb_env)
        mb.label = "mainBoard_PCB"
        sb.label = "sensBoard_PCB"
        full = Compound(
            label="KxWatch_Simple_Full_Master_Assembly",
            children=[base, lid, sbtn, dummies["display"], dummies["battery"], dummies["buzzer"], mb, sb],
        )
        export_step(full, str(out_dir / "KxWatch_Simple_Full_Master_Assembly.step"))
        print("  Exported KxWatch_Simple_Full_Master_Assembly.step")

    print("\nDONE! Simple Box files written to:", out_dir)


if __name__ == "__main__":
    main()
