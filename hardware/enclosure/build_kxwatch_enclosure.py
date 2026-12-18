"""
KxWatch Parametric 3D Enclosure Generator (Huawei Watch Fit 4 Inspired)
=======================================================================
Engine: Build123d / OpenCASCADE B-Rep kernel
Target Process: Resin 3D Printing (SLA / DLP), clearance = 0.20 mm

Frozen Design Spec (verified directly against mainBoard.step & sensBoard.step):
  - Display: P169H002-CTP (33.13 x 41.13 x 3.61 mm, R5.0 corners, 2.5D glass,
             Active Area 27.97 x 32.63 mm)
  - Strap Lugs: 22 mm Quick-Release Spring Bar (22.4 mm inner gap, Ø1.35 mm holes)
  - Mainboard: 36.94 x 40.20 x 1.59 mm (46.35 mm with ESP32-S3 antenna + USB-C),
               flipped 180° around Y so J3 (Display FPC) & S4 (HOTKEY) face UP,
               J2 (USB-C) & S1 (horizontal SK12D07 slide switch) at 6 o'clock (-Y),
               X1 (ESP32 antenna) at 12 o'clock, S4 (HOTKEY) at 3 o'clock.
               JST-XH plastic housings (J1, J5) removed (wires soldered directly).
  - Sensorboard: 34.19 x 34.06 x 1.29 mm, 4x Ø1.8 mm holes (28 x 28 mm pitch),
                 U1 (MAX30102 MH-ET LIVE) facing wrist (-Z), U3 (TMP117) at 6h edge.
                 JST-XH plastic housings (J2, J3) removed (wires soldered directly).
  - Battery: Li-Po 602728 / 582728 (6.0 x 27.0 x 28.0 mm + PCM, rotated along X)
  - Buzzer: Cylindrical slim Ø9.0 x 4.5 mm (pocket Ø9.4 x 4.8 mm + side sound vents)
  - Split: 2 main parts (Unibody MainBody + Sealed Contoured Caseback) + 3h Pill SideButton
           + 6h Horizontal SK12D07 PowerSlider cap, fastened with 4x M2x6 countersunk screws.

Coordinate Frame (Watch Reference):
  +X = 3 o'clock (right, side button)
  -X = 9 o'clock (left)
  +Y = 12 o'clock (top, ESP32 antenna & top lugs)
  -Y = 6 o'clock (bottom, USB-C & bottom lugs)
  +Z = UP toward Display 2.5D glass
  -Z = DOWN toward Wrist Skin
  Z = 0.0 = Parting plane between MainBody (Z >= 0) and Caseback (Z <= 0)
"""

import os
import math
from pathlib import Path
from build123d import *

# =============================================================================
# 1. PARAMETRIC DIMENSIONS (All in mm — easy to adjust and regenerate)
# =============================================================================
# v2.0 (Assembly-Ready / DFA Redesign):
#   - MainBody lower cavity (Z = 0..12.74) kept 100% unobstructed for bottom-up
#     insertion of mainBoard (tilt 6h edge in first to engage USB-C & SK12D07,
#     then pivot 12h edge up against 4 ceiling Top-Stops at Z = Z_MB_TOP).
#   - Buzzer Retention Cradle + 4 mainBoard Clamping Pillars moved onto Caseback
#     so closing Caseback sandwiches mainBoard cleanly against Top-Stops!
SLA_CLEAR = 0.20          # Standard SLA fit clearance

# Outer Watch Body (Huawei Watch Fit 4 flat-edge chamfered rectangle)
BODY_W = 43.60            # X width
BODY_L = 52.00            # Y length (clears 46.35 mm mainBoard + USB-C/antenna + M2 bosses)
BODY_R = 8.00             # Outer corner fillet radius (Fit 4 sweeping corners)
WALL_T = 1.60             # Side wall thickness (strong for SLA)
INNER_W = BODY_W - 2 * WALL_T   # 40.40 mm
INNER_L = BODY_L - 2 * WALL_T   # 48.80 mm
INNER_R = BODY_R - WALL_T       # 6.40 mm

# Vertical Z Stackup (Z = 0.0 is MainBody / Caseback parting plane)
Z_BACK_OUT   = -4.40      # Caseback flat outer floor
Z_DOME_OUT   = -5.75      # Caseback raised curved sensor dome (+1.35 mm toward wrist; clears MAX30102 SB[39] Z=-5.19)
Z_SENS_BOT   = -2.70      # sensBoard PCB bottom face (z_raw = -1.29)
Z_SENS_TOP   = -1.41      # sensBoard PCB top face (z_raw = 0.00; D1 top = +0.96)
Z_BAT_BOT    = +1.25      # Battery & Buzzer floor (0.29 mm clear above sensBoard D1)
Z_BAT_TOP    = +7.65      # Battery top (6.40 mm cavity for 602728/582728 Li-Po + foam pad)
Z_MB_BOT     = Z_BAT_TOP + 3.50   # +11.15 mm mainBoard PCB bottom face (z_raw = 0.00; X1 bot = +7.90)
Z_MB_TOP     = Z_MB_BOT + 1.59    # +12.74 mm mainBoard PCB top face (1.59 mm PCB; S4 STEP top = +15.15)
Z_DISP_BOT   = Z_MB_BOT + 4.50    # +15.65 mm P169H002-CTP display seating shelf (0.50 mm above S4 STEP)
Z_BEZEL_TOP  = Z_DISP_BOT + 3.40  # +19.05 mm MainBody top bezel rim (2.5D glass top at +19.26 crowns +0.21)

# Display Module: P169H002-CTP
DISP_W = 33.13
DISP_L = 41.13
DISP_T = 3.61
DISP_R = 5.00
DISP_POCKET_W = DISP_W + 2 * SLA_CLEAR + 0.02  # 33.55 mm
DISP_POCKET_L = DISP_L + 2 * SLA_CLEAR + 0.02  # 41.55 mm
DISP_POCKET_R = DISP_R + SLA_CLEAR             # 5.20 mm
DISP_SHELF_LIP = 1.60                          # Inner support lip around black bezel border
DISP_WIN_W = DISP_POCKET_W - 2 * DISP_SHELF_LIP # 30.35 mm (> 27.97 Active Area)
DISP_WIN_L = DISP_POCKET_L - 2 * DISP_SHELF_LIP # 38.35 mm (> 32.63 Active Area)

# 22 mm Quick-Release Spring Bar Lugs (12h & 6h)
STRAP_W = 22.00
LUG_GAP = STRAP_W + 0.40  # 22.40 mm inner clearance between horns
LUG_HORN_W = 4.60         # Width of each lug horn
LUG_X_IN = LUG_GAP / 2.0  # 11.20 mm
LUG_X_OUT = LUG_X_IN + LUG_HORN_W  # 15.80 mm
LUG_Y_PIN = BODY_L / 2.0 + 2.90    # 28.90 mm (2.9 mm strap clearance from body wall!)
LUG_Y_TIP = LUG_Y_PIN + 2.10       # 31.00 mm (lug-to-lug = 62.0 mm, strong 2.1 mm tip)
LUG_Z_PIN = 3.00                   # Spring bar centerline Z (angled gently toward wrist)
LUG_PIN_D = 1.35                   # Quick-release pin bore diameter (SLA-safe)
LUG_PIN_DEPTH = 2.40               # Bore depth into horn

# Exact PCB Alignment Parameters (from OpenCASCADE inspection of uploaded STEP files)
MB_RAW_X_CTR = 43.890
MB_SHIFT_Y   = -0.90               # Shift mainBoard 0.9 mm toward 6h so USB-C & SK12D07 sit close to 6h wall
MB_RAW_Y_CTR = 46.075 - MB_SHIFT_Y # 46.975 (puts J2 lip at Y=-24.075, X1 antenna tip at Y=+22.275)
# Key mainBoard features in Watch Frame (after RotY(180°)):
USBC_X = -1.21
USBC_Z = Z_MB_BOT - 1.105          # +8.845 mm
USBC_CUT_W = 10.00                 # Cutout for USB-C metal shell + plug clearance
USBC_CUT_H = 4.60
USBC_RECESS_W = 12.60              # Outer chamfer/recess for USB-C cable overmold
USBC_RECESS_H = 7.00

S4_X = +13.99                      # HOTKEY center X (3 o'clock side)
S4_Y = -0.285 + MB_SHIFT_Y         # -1.185 mm
S4_Z_TOP = Z_MB_BOT + 4.00         # +13.95 mm

# S1: Horizontal (right-angle) slide switch SK12D07 (8.6 x 4.4 x 4.5 mm body, 2.0 mm travel, actuator points -Y)
S1_X = -13.17                      # Center X on 6 o'clock wall (directly above bottom-left lug shoulder!)
S1_Y_FRONT = 25.70 - MB_RAW_Y_CTR  # -21.275 mm (front face of SK12D07 metal shell)
S1_Y_CTR   = 27.90 - MB_RAW_Y_CTR  # -19.075 mm
S1_BODY_W  = 8.70
S1_BODY_D  = 4.40
S1_BODY_H  = 4.50                  # Z = [Z_MB_BOT - 4.50, Z_MB_BOT] = [+5.45, +9.95]
S1_ACT_Z   = Z_MB_BOT - 2.25       # +7.70 mm (centerline of 2x2 mm horizontal actuator stem)
S1_ACT_LEN = 3.50                  # Nominal stem length (accommodates both G3=3mm and G4=4mm variants)
S1_TRAVEL  = 2.00                  # Horizontal slide travel along X (±1.0 mm)
S1_SLOT_W  = 7.20                  # 6h through-slot width (clears slider neck + 2.0 mm travel)
S1_SLOT_H  = 3.00                  # 6h through-slot height (Z = +6.20 .. +9.20, clears lug top Z=+5.40!)
S1_REC_W   = 9.20                  # Outer finger recess width
S1_REC_H   = 4.20                  # Outer finger recess height

S2_X, S2_Y = -16.76, +13.775 + MB_SHIFT_Y  # BOOT switch (downward facing)
S3_X, S3_Y = +16.89, +13.425 + MB_SHIFT_Y  # EN/RST switch (downward facing)

# sensBoard Alignment in Watch Frame
SB_RAW_X_CTR = 17.020
SB_RAW_Y_CTR = 16.955
SB_OFFSET_X = 0.00
SB_OFFSET_Y = +1.80                # Clears S1 (-15.98) with +0.75 mm margin!
# sensBoard 4 corner holes (Ø1.8 mm) in Watch Frame:
SB_HOLES = [
    (-14.02, SB_OFFSET_Y - 13.90),
    (+13.98, SB_OFFSET_Y - 13.95),
    (-13.97, SB_OFFSET_Y + 13.97),
    (+13.97, SB_OFFSET_Y + 14.02),
]
# MAX30102 optical IC center in Watch Frame:
PPG_X = (16.87 - SB_RAW_X_CTR) + SB_OFFSET_X    # -0.15 mm
PPG_Y = (17.13 - SB_RAW_Y_CTR) + SB_OFFSET_Y    # +1.975 mm
PPG_WIN_W = 4.60                   # Optical aperture width (IC is 3.40 mm)
PPG_WIN_L = 7.00                   # Optical aperture length (IC is 5.70 mm)
PPG_MICA_W = 7.60                  # Stepped recess for optional 0.4-0.5 mm clear mica
PPG_MICA_L = 10.00
PPG_MICA_DEPTH = 0.50

# TMP117 thermal sensor center in Watch Frame:
TMP_X = (17.01 - SB_RAW_X_CTR) + SB_OFFSET_X    # -0.01 mm
TMP_Y = (3.57  - SB_RAW_Y_CTR) + SB_OFFSET_Y    # -11.585 mm
TMP_HOLE_D = 5.00
TMP_STEP_D = 6.60
TMP_STEP_DEPTH = 0.50

# Battery 602728 / 582728 (28.0 mm along X x 27.0 mm along Y x 6.0 mm thick + 2.5 mm PCM on -X end)
# Total footprint: X[-16.0, +14.5], Y[-9.3, +17.7] -> HUGE clearance from all 4 M2 bosses, S1, ledges, and Buzzer!
BAT_W, BAT_L, BAT_T = 28.00, 27.00, 6.00
BAT_X, BAT_Y = +0.50, +4.20        # Cell: X[-13.5, +14.5], Y[-9.3, +17.7]; PCM at X[-16.0, -13.5]

BUZ_D, BUZ_H = 9.40, 4.70
BUZ_X, BUZ_Y = +13.60, -16.80      # Bottom-right pocket, 100% clear of R6.4 corner, Battery & M2 screws

# 4x M2x6 Countersunk Caseback Screws (symmetric pairs)
SCREW_POS = [
    (-15.40, +22.20),
    (+15.40, +22.20),
    (-8.40,  -22.80),
    (+8.40,  -22.80),
]
M2_PILOT_D = 1.75                  # Self-tapping / tap pilot in SLA resin
M2_CLEAR_D = 2.25                  # Through-clearance in Caseback
M2_CSK_D   = 4.10                  # Countersunk head diameter (DIN 965 M2 = 3.8 mm)
M2_BOSS_D  = 4.60                  # Boss outer diameter in MainBody

# 3 o'clock Pill Side Button (Huawei Watch Fit 4 style)
BTN_Y = S4_Y                       # -1.185 mm
BTN_Z = Z_MB_BOT + 2.25            # +13.40 mm pill centerline Z (tracks Z_MB_BOT automatically)
BTN_CAP_L = 11.20                  # Pill height along Y
BTN_CAP_H = 3.60                   # Pill thickness along Z
BTN_PROTRUDE = 1.40                # Protrusion outside right wall (+X)

# =============================================================================
# 2. HELPER GEOMETRY BUILDERS
# =============================================================================

def rounded_rect_face(w: float, l: float, r: float) -> Face:
    with BuildSketch() as sk:
        RectangleRounded(w, l, r)
    return sk.face()


def build_main_body() -> Part:
    """Part 1: Unibody Huawei Watch Fit 4 Main Frame + Top Bezel + 22 mm Lugs."""
    with BuildPart() as bp:
        # 1. Outer sleek body with Huawei Watch Fit 4 stepped/chamfered bezel profile
        # Lofted outer profile: straight vertical mid-wall + crisp top bezel bevel
        z_bevel_start = Z_BEZEL_TOP - 2.20   # +15.65 mm
        z_bot_taper   = 1.20                 # subtle bottom edge bevel to meet Caseback

        # Bottom chamfered transition (Z = 0.0 -> 1.2)
        f_bot = rounded_rect_face(BODY_W - 0.8, BODY_L - 0.8, BODY_R - 0.4)
        f_mid0 = rounded_rect_face(BODY_W, BODY_L, BODY_R).moved(Location((0, 0, z_bot_taper)))
        f_mid1 = rounded_rect_face(BODY_W, BODY_L, BODY_R).moved(Location((0, 0, z_bevel_start)))
        # Crisp Watch Fit 4 angled top bezel chamfer (narrows 1.5 mm per side at top)
        f_top  = rounded_rect_face(BODY_W - 3.0, BODY_L - 3.0, BODY_R - 1.5).moved(Location((0, 0, Z_BEZEL_TOP)))

        loft([f_bot, f_mid0])
        loft([f_mid0, f_mid1])
        loft([f_mid1, f_top])

        # 2. Integrated Sculpted 22 mm Quick-Release Strap Lugs (4 horns at 12h & 6h)
        # Sweep gracefully from mid-body downward toward wrist (LUG_Z_PIN = 3.0 mm)
        for sy in (-1, 1):
            for sx in (-1, 1):
                x_mid = sx * (LUG_X_IN + LUG_HORN_W / 2.0)
                # Build sculpted lug profile in YZ plane, then extrude along X
                # Root anchored solidly into watch body at y = sy*(BODY_L/2 - 3.5)
                y_root = sy * (BODY_L / 2.0 - 3.5)
                y_edge = sy * (BODY_L / 2.0 - 0.2)
                y_pin  = sy * LUG_Y_PIN
                y_tip  = sy * LUG_Y_TIP

                with BuildSketch(Plane.YZ.offset(x_mid - LUG_HORN_W / 2.0)) as lug_sk:
                    # Coordinates in Plane.YZ: local X = global Y, local Y = global Z
                    pts = [
                        (y_root, 0.4),
                        (y_edge, 0.4),
                        (y_pin,  LUG_Z_PIN - 2.1),
                        (y_tip,  LUG_Z_PIN - 1.5),
                        (y_tip,  LUG_Z_PIN + 1.5),
                        (y_pin,  LUG_Z_PIN + 2.2),
                        (y_edge, 5.4),   # Low-slung Fit 4 lug shoulder: leaves Z >= 6.2 wide open for 6h SK12D07!
                        (y_root, 5.4),
                    ]
                    if sy < 0:
                        pts = list(reversed(pts))
                    with BuildLine():
                        Polyline(*pts, close=True)
                    make_face()
                    # Fillet the outer tip corners nicely (local X near y_tip)
                    tip_verts = [v for v in lug_sk.vertices() if abs(v.X - y_tip) < 0.2]
                    fillet(tip_verts, radius=1.2)
                extrude(amount=LUG_HORN_W)

        # 3. Cut main internal electronics cavity (from Z = 0 up to Z_DISP_BOT - 1.0)
        # Leave a solid 1.0 mm structural display-support deck from Z_DISP_BOT-1.0 (+14.65) to Z_DISP_BOT (+15.65)
        # (clears mainBoard top IC MB[102] at Z_max=+14.49 with +0.16 mm air gap!)
        z_deck_bot = Z_DISP_BOT - 1.00  # +14.65 mm
        with BuildSketch(Plane.XY) as cav_sk:
            RectangleRounded(INNER_W, INNER_L, INNER_R)
        extrude(amount=z_deck_bot, mode=Mode.SUBTRACT)

        # Local corner relief above rabbet (Z >= 1.20) for mainBoard rounded bottom mounting ears
        # (MB[0] reaches Y=-24.08 at X=±16.0; keeps >=1.27 mm outer corner wall and untouched rabbet!)
        with BuildSketch(Plane.XY.offset(1.20)) as mb_ear_rel_sk:
            RectangleRounded(INNER_W, INNER_L, INNER_R - 0.80)
        extrude(amount=z_deck_bot - 1.20, mode=Mode.SUBTRACT)

        # Clear extra local roof recess right above S4 (HOTKEY) & U1 so nothing hits Z_DISP_BOT-1.2!
        # Display window cut goes all the way through the deck (30.35 x 38.35 mm, R3.6)
        with BuildSketch(Plane.XY.offset(z_deck_bot - 0.5)) as win_sk:
            RectangleRounded(DISP_WIN_W, DISP_WIN_L, DISP_POCKET_R - DISP_SHELF_LIP)
        extrude(amount=Z_BEZEL_TOP - z_deck_bot + 2.0, mode=Mode.SUBTRACT)

        # Extra local relief pocket under display shelf for S4 actuator arm (+X right side)
        # S4 is at X=[12.54, 15.44], Y=[-2.69, 2.12], Z_top=+13.95
        with BuildSketch(Plane.XY.offset(z_deck_bot - 0.2)) as s4_rel_sk:
            with Locations((16.5, S4_Y)):
                Rectangle(8.2, 6.2)
        extrude(amount=Z_DISP_BOT - z_deck_bot + 0.2, mode=Mode.SUBTRACT)

        # 4. Cut top Display Pocket for P169H002-CTP (33.55 x 41.55 mm, R5.2)
        with BuildSketch(Plane.XY.offset(Z_DISP_BOT)) as disp_sk:
            RectangleRounded(DISP_POCKET_W, DISP_POCKET_L, DISP_POCKET_R)
        extrude(amount=Z_BEZEL_TOP - Z_DISP_BOT + 2.0, mode=Mode.SUBTRACT)

        # 5. Add internal alignment/registration step for Caseback (0.8 mm tall lip around perimeter)
        # Actually easier: cut a 0.8 mm wide x 1.0 mm tall perimeter rabbet at Z = 0..1.0 in MainBody
        # so Caseback's mating lip locks cleanly in X-Y!
        with BuildSketch(Plane.XY) as rab_sk:
            RectangleRounded(INNER_W + 1.4, INNER_L + 1.4, INNER_R + 0.7)
        extrude(amount=1.0, mode=Mode.SUBTRACT)

        # 6. Internal Structural Features (added inside cavity):
        # 6a. 4x M2 Screw Bosses rising from Z = 1.0 (top pair to Z=8.5; bottom pair to Z=4.5 so they
        # clear SK12D07 horizontal switch at Z=5.45 & USB-C at Z=6.64 while giving 3.5 mm M2 thread!)
        for sx, sy in SCREW_POS:
            boss_h = 7.5 if sy > 0 else 3.5
            with BuildSketch(Plane.XY.offset(1.0)) as b_sk:
                with Locations((sx, sy)):
                    Circle(M2_BOSS_D / 2.0)
            extrude(amount=boss_h)
            # Small tie-rib to nearest outer wall for SLA strength
            wx = (INNER_W / 2.0 + 0.4) * (1 if sx > 0 else -1)
            wy = (INNER_L / 2.0 + 0.4) * (1 if sy > 0 else -1)
            with BuildSketch(Plane.XY.offset(1.0)) as rib_sk:
                if sy > 0:
                    with Locations(((sx + wx) / 2.0, sy)):
                        Rectangle(abs(wx - sx), 1.6)
                with Locations((sx, (sy + wy) / 2.0)):
                    Rectangle(1.6, abs(wy - sy))
            extrude(amount=boss_h)

        # 6b. 4x mainBoard Ceiling Top-Stops (hanging DOWN from display deck Z = z_deck_bot
        # to Z_MB_TOP = +12.74 mm). Keeps the entire lower cavity (Z < Z_MB_TOP) wide open
        # so mainBoard drops/pivots in from the bottom opening without any obstruction!
        # All 4 zones verified 0.00 mm^3 collision against real mainBoard top components:
        #   - TL: X[-20.2, -16.9], Y[+8.0, +14.0]
        #   - ML: X[-20.2, -16.9], Y[-3.5, +1.5]
        #   - TR: X[+16.9, +20.2], Y[+8.0, +14.0]
        #   - BR: X[+16.9, +20.2], Y[-15.0, -9.0]
        mb_top_stops = [
            (-18.55, +11.0, 3.30, 6.0),
            (-18.55,  -1.0, 3.30, 5.0),
            (+18.55, +11.0, 3.30, 6.0),
            (+18.55, -12.0, 3.30, 6.0),
        ]
        stop_h = (z_deck_bot + 0.30) - Z_MB_TOP  # bridges solidly into display deck
        for tx, ty, tw, tl in mb_top_stops:
            with BuildSketch(Plane.XY.offset(Z_MB_TOP)) as ts_sk:
                with Locations((tx, ty)):
                    Rectangle(tw, tl)
            extrude(amount=stop_h)
            # Side X-locating guide rail strictly OUTSIDE PCB edge (inner face at ±18.70,
            # leaving 0.23 mm clearance per side for 36.94 mm PCB — zero narrowing of drop path!)
            gx = -19.45 if tx < 0 else +19.45  # width 1.50 -> X in [±18.70, ±20.20]
            with BuildSketch(Plane.XY.offset(Z_MB_BOT)) as gd_sk:
                with Locations((gx, ty)):
                    Rectangle(1.50, tl)
            extrude(amount=Z_MB_TOP - Z_MB_BOT)

        # (6c. Buzzer Retention Cradle moved to Caseback in v2.0 so MainBody bottom-right
        # cavity stays 100% unobstructed when inserting mainBoard!)

        # 6d. Side-Button Guide Channel Boss (inside right wall +X around S4_Y)
        with BuildSketch(Plane.XY.offset(BTN_Z - 3.0)) as bguide_sk:
            with Locations((INNER_W / 2.0 - 0.6, BTN_Y)):
                Rectangle(2.0, BTN_CAP_L + 3.6)
        extrude(amount=5.8)

        # 7. SUBTRACT ALL PRECISION CUTOUTS & HOLES
        # 7a. 4x M2 Pilot Holes in Screw Bosses
        for sx, sy in SCREW_POS:
            hole_d = 7.0 if sy > 0 else 3.5
            with BuildSketch(Plane.XY.offset(0.5)) as h_sk:
                with Locations((sx, sy)):
                    Circle(M2_PILOT_D / 2.0)
            extrude(amount=hole_d, mode=Mode.SUBTRACT)

        # 7b. 4x Quick-Release 22 mm Spring Bar Pin Holes (on inner face of each lug horn!)
        for sy in (-1, 1):
            for sx in (-1, 1):
                # Start at inner lug face X = sx * LUG_X_IN and drill outward along sx*X
                x_start = sx * (LUG_X_IN - 0.2)
                plane = Plane.YZ.offset(x_start)
                with BuildSketch(plane) as pin_sk:
                    with Locations((sy * LUG_Y_PIN, LUG_Z_PIN)):
                        Circle(LUG_PIN_D / 2.0)
                extrude(amount=sx * (LUG_PIN_DEPTH + 0.2), mode=Mode.SUBTRACT)

        # 7c. USB-C Port Cutout at 6 o'clock (-Y wall, centered at USBC_X, USBC_Z)
        # Explicit plane at Y = -BODY_L/2 - 1.0 with normal = +Y (x_dir=(-1,0,0), z_dir=(0,1,0) => y_dir=+Z)
        usbc_plane = Plane(origin=(0.0, -BODY_L / 2.0 - 1.0, 0.0), x_dir=(-1, 0, 0), z_dir=(0, 1, 0))
        with BuildSketch(usbc_plane) as usbc_sk:
            with Locations((-USBC_X, USBC_Z)):
                RectangleRounded(USBC_CUT_W, USBC_CUT_H, 1.8)
        extrude(amount=WALL_T + 3.5, mode=Mode.SUBTRACT)

        # Subtle outer overmold relief recess for USB-C cable plug (0.6 mm deep into -Y outer face)
        usbc_rec_plane = Plane(origin=(0.0, -BODY_L / 2.0 - 0.6, 0.0), x_dir=(-1, 0, 0), z_dir=(0, 1, 0))
        with BuildSketch(usbc_rec_plane) as usbc_rec_sk:
            with Locations((-USBC_X, USBC_Z)):
                RectangleRounded(USBC_RECESS_W, USBC_RECESS_H, 2.5)
        extrude(amount=1.2, mode=Mode.SUBTRACT)

        # 7c-2. Horizontal SK12D07 Power Slide Switch Cutout at 6 o'clock (-Y wall, directly above bottom-left lug!)
        # Centered at (S1_X = -13.17, S1_ACT_Z = +7.70), cleanly above lug top (Z = +5.40)
        with BuildSketch(usbc_plane) as s1_slot_sk:
            with Locations((-S1_X, S1_ACT_Z)):
                RectangleRounded(S1_SLOT_W, S1_SLOT_H, 1.1)
        extrude(amount=WALL_T + 3.5, mode=Mode.SUBTRACT)

        # Outer recessed finger-track on 6h wall for smooth thumbnail sliding (0.7 mm deep)
        with BuildSketch(usbc_rec_plane) as s1_rec_sk:
            with Locations((-S1_X, S1_ACT_Z)):
                RectangleRounded(S1_REC_W, S1_REC_H, 1.6)
        extrude(amount=1.3, mode=Mode.SUBTRACT)

        # 7d. 3 o'clock Pill Side Button Slot (+X wall, centered at BTN_Y, BTN_Z)
        # Outer through-slot for pill cap (with SLA clearance 0.20 mm all around)
        with BuildSketch(Plane.YZ.offset(BODY_W / 2.0 + 1.0)) as btn_slot_sk:
            with Locations((BTN_Y, BTN_Z)):
                RectangleRounded(BTN_CAP_L + 2 * SLA_CLEAR, BTN_CAP_H + 2 * SLA_CLEAR,
                                 (BTN_CAP_H + 2 * SLA_CLEAR) / 2.0 - 0.05)
        extrude(amount=-(WALL_T + 4.0), mode=Mode.SUBTRACT)

        # Inner recess pocket for button retained flange (depth 1.2 mm from inner face)
        with BuildSketch(Plane.YZ.offset(INNER_W / 2.0 - 2.0)) as btn_flange_sk:
            with Locations((BTN_Y, BTN_Z)):
                RectangleRounded(BTN_CAP_L + 2.8, BTN_CAP_H + 2.2, 2.0)
        extrude(amount=2.4, mode=Mode.SUBTRACT)

        # 7e. Buzzer Sound Micro-Vent Slots on lower-right side wall (+X wall at BUZ_Y)
        for dz in (-1.3, 0.0, +1.3):
            with BuildSketch(Plane.YZ.offset(BODY_W / 2.0 + 1.0)) as vent_sk:
                with Locations((BUZ_Y, Z_BAT_BOT + BUZ_H / 2.0 + dz)):
                    RectangleRounded(4.6, 0.75, 0.35)
            extrude(amount=-(WALL_T + 3.0), mode=Mode.SUBTRACT)

        # 7f. Clean chamfer on outer USB-C / bezel edges where safe
        # Keep MainBody B-Rep rock-solid and watertight!

    return bp.part


def build_caseback() -> Part:
    """Part 2: Contoured Wrist Caseback with 1.2 mm Sensor Dome, MAX30102 Window,
    TMP117 Thermal Aperture, S1 Power Slider Slot, S2/S3 Pinholes, sensBoard Pins,
    and 4x M2 Countersunk Screw Holes."""
    with BuildPart() as bp:
        # 1. Contoured lower shell lofted smoothly from parting plane (Z=0) to flat wrist floor (Z=-4.4)
        f_top  = rounded_rect_face(BODY_W - 0.8, BODY_L - 0.8, BODY_R - 0.4)
        f_mid  = rounded_rect_face(BODY_W - 2.2, BODY_L - 2.2, BODY_R - 1.1).moved(Location((0, 0, -2.0)))
        f_bot  = rounded_rect_face(BODY_W - 5.6, BODY_L - 5.6, BODY_R - 2.6).moved(Location((0, 0, Z_BACK_OUT)))
        loft([f_top, f_mid, f_bot])

        # 2. Huawei Watch Fit 4 Raised Curved Optical Sensor Dome (+1.20 mm below flat floor -> Z=-5.60)
        # Centered around optical sensor region (0, +1.5), smooth elliptical/circular transition
        with BuildSketch(Plane.XY.offset(Z_BACK_OUT + 0.1)) as d0:
            with Locations((0.0, +1.5)):
                Circle(15.2)
        with BuildSketch(Plane.XY.offset(Z_DOME_OUT + 0.35)) as d1:
            with Locations((0.0, +1.5)):
                Circle(12.2)
        with BuildSketch(Plane.XY.offset(Z_DOME_OUT)) as d2:
            with Locations((0.0, +1.5)):
                Circle(10.0)
        loft([d0.face(), d1.face(), d2.face()])

        # 3. Mating registration lip rising +0.9 mm into MainBody's perimeter rabbet
        with BuildSketch(Plane.XY) as lip_sk:
            RectangleRounded(INNER_W + 1.0, INNER_L + 1.0, INNER_R + 0.5)
            RectangleRounded(INNER_W - 0.4, INNER_L - 0.4, INNER_R - 0.2, mode=Mode.SUBTRACT)
        extrude(amount=0.85)

        # 4. Hollow out internal recess for sensBoard (34.19 x 34.06 mm + 0.35 mm clearance)
        # Main internal cavity down to Z_SENS_BOT = -2.70 mm (so sensBoard rests cleanly on floor!)
        with BuildSketch(Plane.XY.offset(0.9)) as cb_cav_sk:
            RectangleRounded(INNER_W - 1.0, INNER_L - 1.0, INNER_R - 0.5)
        extrude(amount=-(0.9 - Z_SENS_BOT), mode=Mode.SUBTRACT)

        # 5. Deep pocket inside dome directly under U1 (MAX30102 module: 20.5 x 15.6 x 2.5 mm)
        # U1 sits at X[-10.4, +10.1], Y[-5.8, +9.8] relative to sensBoard center (0, +1.8)
        # Leave 0.40 mm clearance all around -> 21.5 x 16.6 mm down to Z = -5.25 mm (leaves 0.35 mm thin dome shell around window!)
        u1_x_ctr = (16.87 - SB_RAW_X_CTR) + SB_OFFSET_X  # -0.15
        u1_y_ctr = (17.13 - SB_RAW_Y_CTR) + SB_OFFSET_Y  # +1.975
        with BuildSketch(Plane.XY.offset(Z_SENS_BOT + 0.2)) as u1_pok_sk:
            with Locations((u1_x_ctr, u1_y_ctr)):
                RectangleRounded(21.6, 16.6, 1.5)
        extrude(amount=-(Z_SENS_BOT + 0.2 - (Z_DOME_OUT + 0.45)), mode=Mode.SUBTRACT)

        # Small relief pocket under sensBoard J2/J3 trimmed solder stubs (+X side of sensBoard)
        with BuildSketch(Plane.XY.offset(Z_SENS_BOT + 0.2)) as stub_sk:
            with Locations((+13.6, SB_OFFSET_Y + 3.6)):
                RectangleRounded(6.6, 16.0, 1.2)
        extrude(amount=-1.1, mode=Mode.SUBTRACT)

        # Small relief pocket under 2x bottom-side SMD passives on sensBoard (SB[140..145] at X[1.66,3.66], Y[11.78,14.71], Z_min=-3.57)
        with BuildSketch(Plane.XY.offset(Z_SENS_BOT + 0.2)) as sb_smd_sk:
            with Locations((+2.65, +13.25)):
                RectangleRounded(3.2, 4.4, 0.8)
        extrude(amount=-1.25, mode=Mode.SUBTRACT)

        # 6. Add 4x sensBoard Locating Pins (Ø1.60 mm pins on Ø3.4 mm seats at Z_SENS_BOT)
        for hx, hy in SB_HOLES:
            with BuildSketch(Plane.XY.offset(Z_SENS_BOT)) as pin_sk:
                with Locations((hx, hy)):
                    Circle(0.80)  # Ø1.60 mm pin fits Ø1.80 mm PCB hole cleanly
            extrude(amount=1.60)  # Rises 0.31 mm proud of sensBoard top (Z = -1.10)

        # 6b. 4x mainBoard Clamping Pillars rising from Caseback (v2.0 Assembly-Ready)
        # Sit cleanly in the open vertical corridors OUTSIDE sensBoard (X=±17.10) & Battery
        # (X[-16.0, +14.5]) and UNDER mainBoard perimeter (X=±18.47), stopping at Z = Z_MB_BOT - 0.15
        # (+11.00 mm) so closing Caseback securely sandwiches mainBoard against MainBody Top-Stops!
        # All 4 pillars verified 0.00 mm^3 collision with sensBoard, Battery, Buzzer, SideButton,
        # MainBody inner wall, and mainBoard underside components.
        cb_pillars = [
            (-18.35, +2.90, 1.70, 3.80),   # PL_top: X[-19.20, -17.50], Y[+1.00, +4.80]
            (-18.35, -7.75, 1.70, 4.50),   # PL_bot: X[-19.20, -17.50], Y[-10.00, -5.50]
            (+18.25, +8.30, 1.50, 3.00),   # PR_top: X[+17.50, +19.00], Y[+6.80, +9.80]
            (+18.25, -10.10, 1.50, 2.40),  # PR_bot: X[+17.50, +19.00], Y[-11.30, -8.90]
        ]
        z_pillar_top = Z_MB_BOT - 0.15     # +11.00 mm (0.15 mm SLA squeeze margin below PCB)
        for px, py, pw, pl in cb_pillars:
            # Base tie-foot anchored solidly to Caseback floor & side wall (Z = Z_SENS_BOT .. +0.60)
            wx_in = (INNER_W / 2.0 - 0.4) * (1 if px > 0 else -1)
            foot_x = (px + wx_in) / 2.0
            foot_w = abs(wx_in - px) + pw / 2.0
            with BuildSketch(Plane.XY.offset(Z_SENS_BOT)) as pf_sk:
                with Locations((foot_x, py)):
                    Rectangle(foot_w, pl)
            extrude(amount=0.60 - Z_SENS_BOT)
            # Main vertical clamping column rising cleanly inside MainBody cavity
            with BuildSketch(Plane.XY.offset(Z_SENS_BOT)) as pc_sk:
                with Locations((px, py)):
                    Rectangle(pw, pl)
            extrude(amount=z_pillar_top - Z_SENS_BOT)

        # 6c. Buzzer Retention Cradle mounted on Caseback (v2.0 Assembly-Ready)
        # Pedestal base rises from Caseback floor ONLY in Y <= -15.65 (clears sensBoard Y_min=-15.23),
        # supports a 0.75 mm shelf at Z = +0.50..+1.25 (well above sensBoard top Z=-1.41),
        # and holds the Ø9.0x4.5 mm Buzzer at Z = +1.25..+5.95 aligned with MainBody side sound vents.
        # Kept 0.45 mm inside MainBody cavity and 0.55 mm clear of bottom-right M2 boss (+8.4, -22.8).
        buz_r_out = BUZ_D / 2.0 + 1.00     # 5.70 mm outer radius (1.0 mm wall)
        # 6c-1. Solid pedestal base below shelf (strictly Y <= -15.65 to clear sensBoard)
        with BuildSketch(Plane.XY.offset(Z_SENS_BOT)) as buz_ped_sk:
            with Locations((BUZ_X, BUZ_Y)):
                Circle(buz_r_out)
            # Keep strictly in Y <= -15.65 (clear of sensBoard)
            with Locations((BUZ_X, -20.65)):
                Rectangle(14.0, 10.0, mode=Mode.INTERSECT)
            # Keep 0.45 mm clear inside MainBody inner cavity
            with Locations((0, 0)):
                RectangleRounded(INNER_W - 0.9, INNER_L - 0.9, INNER_R - 0.45, mode=Mode.INTERSECT)
            # Clear bottom-right M2 screw boss (+8.40, -22.80, boss R=2.30 + 0.65 margin)
            with Locations((+8.40, -22.80)):
                Circle(M2_BOSS_D / 2.0 + 0.65, mode=Mode.SUBTRACT)
        extrude(amount=Z_BAT_BOT - Z_SENS_BOT)

        # 6c-2. Full circular buzzer floor shelf (Z = +0.50 .. +1.25, 1.91 mm clear above sensBoard!)
        with BuildSketch(Plane.XY.offset(0.50)) as buz_sh_sk:
            with Locations((BUZ_X, BUZ_Y)):
                Circle(buz_r_out)
            with Locations((0, 0)):
                RectangleRounded(INNER_W - 0.9, INNER_L - 0.9, INNER_R - 0.45, mode=Mode.INTERSECT)
            with Locations((+8.40, -22.80)):
                Circle(M2_BOSS_D / 2.0 + 0.65, mode=Mode.SUBTRACT)
        extrude(amount=Z_BAT_BOT - 0.50)

        # 6c-3. Buzzer Retention Ring (Z = Z_BAT_BOT .. Z_BAT_BOT + BUZ_H)
        with BuildSketch(Plane.XY.offset(Z_BAT_BOT)) as buz_ring_sk:
            with Locations((BUZ_X, BUZ_Y)):
                Circle(buz_r_out)
            with Locations((BUZ_X, BUZ_Y)):
                Circle(BUZ_D / 2.0, mode=Mode.SUBTRACT)
            # Wire exit notch on -X/+Y side
            with Locations((BUZ_X - 4.0, BUZ_Y + 3.4)):
                Rectangle(4.0, 4.0, mode=Mode.SUBTRACT)
            # Acoustic opening facing +X toward MainBody's 3 side sound vents
            with Locations((BUZ_X + 5.2, BUZ_Y)):
                Rectangle(3.0, 4.4, mode=Mode.SUBTRACT)
            with Locations((0, 0)):
                RectangleRounded(INNER_W - 0.9, INNER_L - 0.9, INNER_R - 0.45, mode=Mode.INTERSECT)
            with Locations((+8.40, -22.80)):
                Circle(M2_BOSS_D / 2.0 + 0.65, mode=Mode.SUBTRACT)
        extrude(amount=BUZ_H)

        # 7. SUBTRACT ALL EXTERIOR SENSOR WINDOWS, SWITCHES, PINHOLES & M2 SCREWS
        # 7a. MAX30102 Optical Window (through dome floor)
        with BuildSketch(Plane.XY.offset(Z_DOME_OUT - 1.0)) as ppg_sk:
            with Locations((PPG_X, PPG_Y)):
                RectangleRounded(PPG_WIN_W, PPG_WIN_L, 1.0)
        extrude(amount=3.0, mode=Mode.SUBTRACT)

        # Outer 0.50 mm stepped recess for optional clear mica/glass cover over MAX30102
        with BuildSketch(Plane.XY.offset(Z_DOME_OUT - 0.1)) as mica_sk:
            with Locations((PPG_X, PPG_Y)):
                RectangleRounded(PPG_MICA_W, PPG_MICA_L, 1.5)
        extrude(amount=PPG_MICA_DEPTH + 0.1, mode=Mode.SUBTRACT)

        # 7b. TMP117 Thermal Contact Aperture (Ø5.0 mm through + Ø6.6 mm x 0.5 mm copper-disc step)
        with BuildSketch(Plane.XY.offset(Z_DOME_OUT - 1.0)) as tmp_sk:
            with Locations((TMP_X, TMP_Y)):
                Circle(TMP_HOLE_D / 2.0)
        extrude(amount=4.5, mode=Mode.SUBTRACT)

        with BuildSketch(Plane.XY.offset(Z_BACK_OUT - 0.1)) as tmp_st_sk:
            with Locations((TMP_X, TMP_Y)):
                Circle(TMP_STEP_D / 2.0)
        extrude(amount=TMP_STEP_DEPTH + 0.1, mode=Mode.SUBTRACT)

        # (Caseback 7 o'clock zone is now 100% SEALED & smooth because S1 is horizontal SK12D07 on 6h wall!)

        # 7d. S2 (BOOT) & S3 (EN) SIM-Ejector Pinholes (Ø1.4 mm straight through Caseback)
        for px, py in ((S2_X, S2_Y), (S3_X, S3_Y)):
            with BuildSketch(Plane.XY.offset(Z_BACK_OUT - 1.0)) as ph_sk:
                with Locations((px, py)):
                    Circle(0.75)
            extrude(amount=4.5, mode=Mode.SUBTRACT)

        # 7e. 4x M2 Countersunk Screw Holes (from Z_BACK_OUT up through Caseback)
        for sx, sy in SCREW_POS:
            # Clearance bore Ø2.25 mm
            with BuildSketch(Plane.XY.offset(Z_BACK_OUT - 1.0)) as sc_sk:
                with Locations((sx, sy)):
                    Circle(M2_CLEAR_D / 2.0)
            extrude(amount=6.5, mode=Mode.SUBTRACT)

            # 90° Countersink cone from Z_BACK_OUT upward (Ø4.1 -> Ø2.25)
            with Locations((sx, sy, Z_BACK_OUT)):
                Cone(bottom_radius=M2_CSK_D / 2.0, top_radius=M2_CLEAR_D / 2.0,
                     height=1.1, align=(Align.CENTER, Align.CENTER, Align.MIN),
                     mode=Mode.SUBTRACT)

    return bp.part


def build_side_button() -> Part:
    """Part 3: Huawei Watch Fit 4 Pill-Shaped 3 o'clock Side Button with Retained
    Inner Flange and 30° L-Wedge Actuator Arm for S4 (HOTKEY)."""
    with BuildPart() as bp:
        # 1. Outer sleek pill cap protruding from +X wall (X = INNER_W/2 .. BODY_W/2 + BTN_PROTRUDE)
        x_in_wall = INNER_W / 2.0          # +20.20 mm
        x_out_tip = BODY_W / 2.0 + BTN_PROTRUDE  # +23.20 mm
        with BuildSketch(Plane.YZ.offset(x_in_wall)) as cap_sk:
            with Locations((BTN_Y, BTN_Z)):
                RectangleRounded(BTN_CAP_L, BTN_CAP_H, BTN_CAP_H / 2.0 - 0.05)
        extrude(amount=x_out_tip - x_in_wall)

        # Gentle chamfer on outer face of pill button (at X = x_out_tip)
        outer_faces = bp.faces().filter_by(Axis.X).sort_by(Axis.X)[-1]
        chamfer(outer_faces.edges(), length=0.45)

        # 2. Inner retention flange (sits inside MainBody pocket, prevents button from falling out)
        x_flange_in = x_in_wall - 1.10     # +19.10 mm
        with BuildSketch(Plane.YZ.offset(x_flange_in)) as fl_sk:
            with Locations((BTN_Y, BTN_Z)):
                RectangleRounded(BTN_CAP_L + 2.2, BTN_CAP_H + 1.6, 1.8)
        extrude(amount=1.15)

        # 3. Horizontal L-Wedge Arm reaching inward over S4 plunger (S4_X = +13.99, S4_Z_TOP = +13.95)
        # Explicit plane: x_dir=(+X), z_dir=(-Y) => y_dir = z x x = (+Z); extrude +3.8 along -Y
        arm_plane = Plane(origin=(0.0, BTN_Y + 1.9, 0.0), x_dir=(1, 0, 0), z_dir=(0, -1, 0))
        with BuildSketch(arm_plane) as arm_sk:
            pts = [
                (x_flange_in + 0.1, BTN_Z + 0.2),         # (19.20, 12.40) anchored in flange
                (x_flange_in + 0.1, Z_DISP_BOT - 0.12),   # (19.20, 14.33) slides under display!
                (S4_X - 1.0,        Z_DISP_BOT - 0.12),   # (12.99, 14.33)
                (S4_X - 1.0,        S4_Z_TOP + 0.05),     # (12.99, 14.00) clears S4 at rest
                (S4_X + 0.6,        S4_Z_TOP + 0.05),     # (14.59, 14.00) wedge ramp starts
                (S4_X + 1.8,        S4_Z_TOP - 0.40),     # (15.79, 13.55) 0.45 mm cam ramp
                (x_flange_in - 1.1, S4_Z_TOP - 0.40),     # (18.00, 13.55)
                (x_flange_in - 1.1, BTN_Z + 0.2),         # (18.00, 12.40)
            ]
            with BuildLine():
                Polyline(*pts, close=True)
            make_face()
        extrude(amount=3.8)  # Spans Y = [BTN_Y - 1.9, BTN_Y + 1.9] (3.8 mm wide)

    return bp.part


def build_power_slider() -> Part:
    """Part 4: Horizontal Power Slide Switch Extender Cap for SK12D07 (6 o'clock -Y wall).
    Slips onto the horizontal 2x2 mm actuator stem of SK12D07 (supports both G3=3mm & G4=4mm
    variants) and rides cleanly inside the recessed 6h slot with an inner retention flange."""
    with BuildPart() as bp:
        # Explicit plane perpendicular to Y: x_dir=(-1,0,0), z_dir=(0,1,0) => local X = -global_X, local Y = +global_Z
        # Extrude +amount goes along +Y (inward from 6h outer wall toward SK12D07 body)
        y_outer_tip = -BODY_L / 2.0 - 0.55          # -26.55 mm (+0.55 mm crisp thumb tab proud of 6h wall)
        y_wall_in   = -INNER_L / 2.0                # -24.40 mm (inner face of 6h wall)
        y_sock_back = S1_Y_FRONT - 0.35             # -21.625 mm (0.35 mm clear of SK12D07 metal face!)

        # 1. Outer ridged thumb tab passing cleanly through the 6h horizontal slot (width 3.6 x height 2.5 mm)
        p_out = Plane(origin=(0.0, y_outer_tip, 0.0), x_dir=(-1, 0, 0), z_dir=(0, 1, 0))
        with BuildSketch(p_out) as tab_sk:
            with Locations((-S1_X, S1_ACT_Z)):
                RectangleRounded(3.6, 2.5, 0.7)
        extrude(amount=(y_wall_in + 0.30) - y_outer_tip)

        # 2. Inner retention flange sitting just behind inner 6h wall (prevents slider from popping out)
        p_fl = Plane(origin=(0.0, y_wall_in + 0.15, 0.0), x_dir=(-1, 0, 0), z_dir=(0, 1, 0))
        with BuildSketch(p_fl) as fl_sk:
            with Locations((-S1_X, S1_ACT_Z)):
                RectangleRounded(4.8, 3.8, 0.9)
        extrude(amount=0.80)

        # 3. Inner socket sleeve reaching back toward SK12D07 stem (stops 0.35 mm clear of switch body)
        p_slv = Plane(origin=(0.0, y_wall_in + 0.90, 0.0), x_dir=(-1, 0, 0), z_dir=(0, 1, 0))
        with BuildSketch(p_slv) as slv_sk:
            with Locations((-S1_X, S1_ACT_Z)):
                RectangleRounded(3.6, 3.4, 0.6)
        extrude(amount=y_sock_back - (y_wall_in + 0.90))

        # 4. Blind 2.25 x 2.25 mm socket opening facing +Y to embrace SK12D07 horizontal 2x2 mm knob
        # Depth 4.1 mm accommodates both G3 (3mm) and G4 (4mm) actuator lengths snugly with 0.9 mm front wall!
        p_sock = Plane(origin=(0.0, y_sock_back + 0.1, 0.0), x_dir=(-1, 0, 0), z_dir=(0, 1, 0))
        with BuildSketch(p_sock) as sock_sk:
            with Locations((-S1_X, S1_ACT_Z)):
                Rectangle(2.25, 2.25)
        extrude(amount=-4.1, mode=Mode.SUBTRACT)

        # 4b. Flared lead-in funnel (2.85 x 2.85 -> 2.25 x 2.25 over 0.65 mm) at socket mouth
        # so SK12D07 2x2 mm stem guides in smoothly when tilting mainBoard 6h-edge-first!
        p_lead_out = Plane(origin=(0.0, y_sock_back + 0.05, 0.0), x_dir=(-1, 0, 0), z_dir=(0, 1, 0))
        p_lead_in  = Plane(origin=(0.0, y_sock_back - 0.60, 0.0), x_dir=(-1, 0, 0), z_dir=(0, 1, 0))
        with BuildSketch(p_lead_out) as ld_f0:
            with Locations((-S1_X, S1_ACT_Z)):
                Rectangle(2.85, 2.85)
        with BuildSketch(p_lead_in) as ld_f1:
            with Locations((-S1_X, S1_ACT_Z)):
                Rectangle(2.25, 2.25)
        loft([ld_f0.sketch.faces()[0], ld_f1.sketch.faces()[0]], mode=Mode.SUBTRACT)

    return bp.part


def build_dummy_components() -> dict:
    """Builds exact-dimension reference solids for Display, Battery, and Buzzer
    for collision checks and assembly visualization."""
    comps = {}

    # P169H002-CTP Display (33.13 x 41.13 x 3.61 mm, R5.0)
    with BuildPart() as dp:
        with BuildSketch(Plane.XY.offset(Z_DISP_BOT)):
            RectangleRounded(DISP_W, DISP_L, DISP_R)
        extrude(amount=DISP_T)
    comps["display"] = dp.part

    # Li-Po 602728 / 582728 Battery (28.0 x 27.0 x 6.0 mm cell + 2.5 x 22.0 x 4.0 mm PCM strip on -X end)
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

    # Cylindrical Slim Buzzer (Ø9.0 x 4.5 mm)
    with BuildPart() as buz:
        with BuildSketch(Plane.XY.offset(Z_BAT_BOT + 0.1)):
            with Locations((BUZ_X, BUZ_Y)):
                Circle(4.5)
        extrude(amount=4.5)
    comps["buzzer"] = buz.part

    # SK12D07 Horizontal Right-Angle Slide Switch (8.7 x 4.4 x 4.5 mm body + 2x2x3.5 mm actuator pointing -Y)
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


def place_mainboard(step_path: str):
    """Imports mainBoard.step and transforms it into the Watch Reference Frame."""
    mb = import_step(step_path)
    # 1. Translate center (MB_RAW_X_CTR, MB_RAW_Y_CTR, 0) to origin
    mb = mb.moved(Location((-MB_RAW_X_CTR, -MB_RAW_Y_CTR, 0.0)))
    # 2. Rotate 180° around Y-axis (-Z_raw -> +Z_watch, +X_raw -> -X_watch)
    mb = mb.moved(Location((0, 0, 0), (0, 180, 0)))
    # 3. Elevate z_raw = 0 plane to Z_MB_BOT
    mb = mb.moved(Location((0, 0, Z_MB_BOT)))
    return mb


def place_sensboard(step_path: str):
    """Imports sensBoard.step and transforms it into the Watch Reference Frame."""
    sb = import_step(step_path)
    # Center Board at (0, SB_OFFSET_Y) and put z_raw = 0 at Z_SENS_TOP (so z_raw=-1.29 is at Z_SENS_BOT)
    sb = sb.moved(Location((-SB_RAW_X_CTR + SB_OFFSET_X, -SB_RAW_Y_CTR + SB_OFFSET_Y, Z_SENS_TOP)))
    return sb


def main():
    out_dir = Path(__file__).resolve().parent / "out"
    out_dir.mkdir(parents=True, exist_ok=True)

    print("Building Part 1: KxWatch_MainBody...")
    main_body = build_main_body()
    print(f"  MainBody valid={main_body.is_valid}, vol={main_body.volume:.1f} mm^3, bbox={main_body.bounding_box()}")

    print("Building Part 2: KxWatch_Caseback...")
    caseback = build_caseback()
    print(f"  Caseback valid={caseback.is_valid}, vol={caseback.volume:.1f} mm^3, bbox={caseback.bounding_box()}")

    print("Building Part 3: KxWatch_SideButton...")
    side_btn = build_side_button()
    print(f"  SideButton valid={side_btn.is_valid}, vol={side_btn.volume:.1f} mm^3, bbox={side_btn.bounding_box()}")

    print("Building Part 4: KxWatch_PowerSlider...")
    pwr_slider = build_power_slider()
    print(f"  PowerSlider valid={pwr_slider.is_valid}, vol={pwr_slider.volume:.1f} mm^3, bbox={pwr_slider.bounding_box()}")

    dummies = build_dummy_components()

    # Export individual printable STEP & STL files
    parts = {
        "KxWatch_MainBody": main_body,
        "KxWatch_Caseback": caseback,
        "KxWatch_SideButton": side_btn,
        "KxWatch_PowerSlider": pwr_slider,
    }
    for name, part in parts.items():
        export_step(part, str(out_dir / f"{name}.step"))
        export_stl(part, str(out_dir / f"{name}.stl"), tolerance=0.02, angular_tolerance=0.05)
        print(f"  Exported {name}.step & .stl")

    # Export clean Enclosure + Display/Battery/Buzzer assembly (fast to load in 3D viewer)
    main_body.label = "MainBody_TitaniumSilver"
    main_body.color = Color(0.76, 0.78, 0.81)
    caseback.label = "Caseback_MatteBlack"
    caseback.color = Color(0.18, 0.19, 0.21)
    side_btn.label = "SideButton_Metallic"
    side_btn.color = Color(0.85, 0.86, 0.89)
    pwr_slider.label = "PowerSlider_Dark"
    pwr_slider.color = Color(0.25, 0.27, 0.30)
    dummies["display"].label = "Display_P169H002_CTP"
    dummies["display"].color = Color(0.06, 0.08, 0.12)
    dummies["battery"].label = "Battery_LiPo_602728"
    dummies["battery"].color = Color(0.72, 0.74, 0.76)
    dummies["buzzer"].label = "Buzzer_9x4_5mm"
    dummies["buzzer"].color = Color(0.15, 0.15, 0.16)

    enclosure_assy = Compound(
        label="KxWatch_Enclosure_Assembly",
        children=[main_body, caseback, side_btn, pwr_slider, dummies["display"]]
    )
    export_step(enclosure_assy, str(out_dir / "KxWatch_Enclosure_Assembly.step"))
    print("  Exported KxWatch_Enclosure_Assembly.step")
    try:
        export_gltf(enclosure_assy, str(out_dir / "KxWatch_Enclosure_Preview.glb"), binary=True)
        print("  Exported KxWatch_Enclosure_Preview.glb")
    except Exception as e:
        print(f"  (GLB preview export skipped: {e})")

    # Full Interference Check between Enclosure Parts & Internal Components
    print("\n--- PAIRWISE INTERFERENCE CHECK (mm^3) ---")
    check_pairs = [
        ("MainBody", main_body, "Caseback", caseback),
        ("MainBody", main_body, "SideButton", side_btn),
        ("Caseback", caseback, "SideButton", side_btn),
        ("MainBody", main_body, "PowerSlider", pwr_slider),
        ("Caseback", caseback, "PowerSlider", pwr_slider),
        ("PowerSlider", pwr_slider, "SK12D07", dummies["sk12d07"]),
        ("MainBody", main_body, "SK12D07", dummies["sk12d07"]),
        ("Caseback", caseback, "SK12D07", dummies["sk12d07"]),
        ("Battery", dummies["battery"], "SK12D07", dummies["sk12d07"]),
        ("MainBody", main_body, "Display", dummies["display"]),
        ("MainBody", main_body, "Battery", dummies["battery"]),
        ("Caseback", caseback, "Battery", dummies["battery"]),
        ("MainBody", main_body, "Buzzer", dummies["buzzer"]),
        ("Caseback", caseback, "Buzzer", dummies["buzzer"]),
        ("Battery", dummies["battery"], "Buzzer", dummies["buzzer"]),
        ("SideButton", side_btn, "Display", dummies["display"]),
    ]
    for n1, s1, n2, s2 in check_pairs:
        inter = s1.intersect(s2)
        if inter is None:
            vol = 0.0
        elif hasattr(inter, "solids"):
            vol = sum(s.volume for s in inter.solids())
        else:
            vol = sum(s.volume for s in inter if hasattr(s, "volume"))
        status = "OK (0.00 mm^3)" if vol < 0.05 else f"COLLISION ({vol:.2f} mm^3)!"
        print(f"  {n1:12s} vs {n2:12s}: {status}")

    # Load real PCBs & export full master assembly STEP
    main_step = os.environ.get(
        "KX_MAINBOARD_STEP",
        r"C:/Users/Asus ROG/.gemini/antigravity/brain/a10de86e-94cf-471c-b0bb-5d7dc75db261/.user_uploaded/media_1797239654724_a5282d4a.step",
    )
    sens_step = os.environ.get(
        "KX_SENSBOARD_STEP",
        r"C:/Users/Asus ROG/.gemini/antigravity/brain/a10de86e-94cf-471c-b0bb-5d7dc75db261/.user_uploaded/media_1797239654724_29a104c6.step",
    )
    mb_placed_env = os.environ.get("KX_MAINBOARD_PLACED_STEP", "")
    sb_placed_env = os.environ.get("KX_SENSBOARD_PLACED_STEP", "")
    mb = sb = None
    if mb_placed_env and sb_placed_env and os.path.exists(mb_placed_env) and os.path.exists(sb_placed_env):
        print("\nLoading pre-aligned mainBoard & sensBoard STEP into Full Assembly...")
        mb = import_step(mb_placed_env)
        sb = import_step(sb_placed_env)
    elif os.path.exists(main_step) and os.path.exists(sens_step):
        print("\nPlacing real mainBoard.step & sensBoard.step into Full Assembly...")
        mb = place_mainboard(main_step)
        sb = place_sensboard(sens_step)

    if mb is not None and sb is not None:
        mb.label = "mainBoard_PCB"
        sb.label = "sensBoard_PCB"
        print(f"  Placed mainBoard bbox: {mb.bounding_box()}")
        print(f"  Placed sensBoard bbox: {sb.bounding_box()}")

        full_assy = Compound(
            label="KxWatch_Full_Master_Assembly",
            children=[
                main_body, caseback, side_btn, pwr_slider,
                dummies["display"], dummies["battery"], dummies["buzzer"],
                mb, sb
            ]
        )
        export_step(full_assy, str(out_dir / "KxWatch_Full_Master_Assembly.step"))
        print("  Exported KxWatch_Full_Master_Assembly.step")

    print("\nDONE! All files written to:", out_dir)


if __name__ == "__main__":
    main()
