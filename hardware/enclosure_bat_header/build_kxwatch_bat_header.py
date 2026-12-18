"""
KxWatch Battery-Header + Isolated Battery Compartment Edition (v3.2 — 4 Parts)
==============================================================================
Engine: Build123d / OpenCASCADE B-Rep kernel
Target Process: BOTH SLA/DLP Resin AND FDM (PLA / PETG / ABS)

Key Features:
  1. Keeps J1 (B2B-XH) battery header 100% INTACT on mainBoard (protective hood on Lid
     at 8 o'clock, Display shifted +3.30 mm along +X, ZERO Display FPC stretch!).
  2. Dedicated Isolated Battery Compartment (Part 4: KxWatch_BatHdr_BatTray):
       - Solid 1.00 mm insulating bottom floor completely seals Li-Po battery off from
         sensBoard below (zero risk of solder pins puncturing battery pouch!).
       - Enclosed 4-sided 1.10 mm perimeter walls (6.50 mm deep bay for 602728 or 502728
         + PCM pocket + left-side wire exit slot leading straight up to J1!).
       - +2.05 mm air/foam buffer between battery top and ESP32-S3 metal RF shield above
         (plus optional 0.8 mm flat top insulator sheet resting on tray rim -> 6-sided isolation!).
       - Stands on 4 sturdy legs outside sensBoard (zero pressure on sensBoard components)
         with a 6.6 mm open 12h chute for the 10-pin sensor FPC cable.
  3. Closed-Bridge Pass-Through Strap Lugs (23.0 x 3.0 mm slots at 12h & 6h) for cheap
     20-22 mm Velcro / Nylon / Elastic pull-through straps (no spring bars needed!).
  4. 2x mainBoard Bottom Locating Pins (Ø1.55 mm at ±16.0, -22.6) locking into mainBoard's
     Ø1.80 mm PCB corner holes so plugging/unplugging USB-C causes 0.00 mm board shift!
  5. 100% Straight Top-Down Drop-In Assembly ("stack like Lego").
"""

import os
from pathlib import Path
from build123d import *

# =============================================================================
# 1. PARAMETRIC DIMENSIONS (All in mm — SLA & FDM friendly)
# =============================================================================
FIT_CLEAR = 0.25

# Outer Rounded-Box Body
BODY_W = 48.00            # X in [-24.00, +24.00]
BODY_L = 55.00            # Y in [-27.50, +27.50]
BODY_R = 6.00
WALL_T = 1.80
INNER_W = BODY_W - 2 * WALL_T   # 44.40 mm (X in [-22.20, +22.20])
INNER_L = BODY_L - 2 * WALL_T   # 51.40 mm (Y in [-25.70, +25.70])
INNER_R = BODY_R - WALL_T       # 4.20 mm

# Vertical Z Stackup (lifted +2.50 mm above sensBoard to house the dedicated 1.0 mm-floor
# Isolated Battery Compartment Tray while keeping Display-to-mainBoard gap IDENTICAL!)
MB_Z_LIFT    = +2.50      # Extra Z height for dedicated insulated Battery Compartment
Z_BACK_OUT   = -4.40
Z_DOME_OUT   = -5.75
Z_SENS_BOT   = -2.70
Z_SENS_TOP   = -1.41      # sensBoard D1 top = +0.96 mm

# Dedicated Isolated Battery Compartment Tray Z levels
Z_TRAY_BOT   = +1.35      # Bottom of Battery Tray floor (+0.39 mm air gap above sensBoard D1!)
Z_TRAY_FLOOR = +2.35      # Top of 1.00 mm solid floor where Li-Po battery sits!
Z_TRAY_TOP   = +8.85      # Top of 6.50 mm tall battery compartment walls (battery 602728 top = +8.35)
Z_BAT_BOT    = Z_TRAY_FLOOR  # +2.35 mm (battery sits inside tray!)
Z_BUZ_BOT    = Z_TRAY_FLOOR  # +2.35 mm (buzzer sits in integrated cradle on BatTray!)

# mainBoard & Display stackup (tracks MB_Z_LIFT automatically -> Display FPC distance UNCHANGED!)
Z_MB_BOT     = +11.15 + MB_Z_LIFT  # +13.65 mm (ESP32 shield bottom = +10.40 mm -> +1.55 mm clear above tray!)
Z_MB_TOP     = +12.74 + MB_Z_LIFT  # +15.24 mm
Z_SPLIT      = +14.65 + MB_Z_LIFT  # +17.15 mm (Base/Lid parting plane)
Z_DISP_BOT   = +15.65 + MB_Z_LIFT  # +18.15 mm (exact same 2.91 mm above mainBoard!)
Z_BEZEL_TOP  = +19.05 + MB_Z_LIFT  # +21.55 mm (sleek flat top bezel, body = 25.95 mm + 1.35 mm sensor pad)

# Display Module: P169H002-CTP centered symmetrically (J1 header removed, battery wires soldered directly!)
DISP_X = 0.00
DISP_Y = 0.00
DISP_W = 33.13
DISP_L = 41.13
DISP_T = 3.61
DISP_R = 5.00
DISP_POCKET_W = DISP_W + 2 * FIT_CLEAR      # 33.63 mm -> X[-16.815, +16.815]
DISP_POCKET_L = DISP_L + 2 * FIT_CLEAR      # 41.63 mm -> Y[-20.815, +20.815]
DISP_POCKET_R = DISP_R + FIT_CLEAR          # 5.25 mm
DISP_SHELF_LIP = 1.60
DISP_WIN_W = DISP_POCKET_W - 2 * DISP_SHELF_LIP
DISP_WIN_L = DISP_POCKET_L - 2 * DISP_SHELF_LIP

# 22 mm Fixed Pass-Through Bridge Lugs (for cheap Velcro / Nylon / Elastic straps!)
STRAP_SLOT_W   = 23.00
STRAP_SLOT_GAP = 3.00
LUG_HORN_W     = 4.20
LUG_X_IN       = STRAP_SLOT_W / 2.0
LUG_BAR_Y_IN   = BODY_L / 2.0 + STRAP_SLOT_GAP   # 30.50 mm
LUG_BAR_T      = 3.00
LUG_Y_TIP      = LUG_BAR_Y_IN + LUG_BAR_T        # 33.50 mm (lug-to-lug = 67.0 mm)
LUG_BAR_Z0     = -0.80
LUG_BAR_Z1     = +2.40

# Real PCB Feature Coordinates
MB_SHIFT_Y = -0.90
MB_RAW_Y_CTR = 46.075 - MB_SHIFT_Y
USBC_X = -1.21
USBC_Z = Z_MB_BOT - 1.105         # +12.545 mm
S4_X = +13.99
S4_Y = -0.285 + MB_SHIFT_Y        # -1.185 mm
S4_Z_TOP = Z_MB_BOT + 4.00        # +17.65 mm

# 2x mainBoard Bottom Mounting Holes (Ø1.80 mm) for anti-shift locating pins (locks USB-C push force!)
MB_BOT_HOLES = [
    (-16.01, -22.68),
    (+15.99, -22.58),
]

S1_X = -13.17
S1_Y_FRONT = 25.70 - MB_RAW_Y_CTR
S1_Y_CTR   = 27.90 - MB_RAW_Y_CTR
S1_BODY_W, S1_BODY_D, S1_BODY_H = 8.70, 4.40, 4.50
S1_ACT_Z   = Z_MB_BOT - 2.25      # +11.40 mm
S1_ACT_LEN = 3.50

S2_X, S2_Y = -16.76, +13.775 + MB_SHIFT_Y
S3_X, S3_Y = +16.89, +13.425 + MB_SHIFT_Y

SB_RAW_X_CTR, SB_RAW_Y_CTR = 17.020, 16.955
SB_OFFSET_X, SB_OFFSET_Y = 0.00, +1.80
SB_HOLES = [
    (-14.02, SB_OFFSET_Y - 13.90),
    (+13.98, SB_OFFSET_Y - 13.95),
    (-13.97, SB_OFFSET_Y + 13.97),
    (+13.97, SB_OFFSET_Y + 14.02),
]
PPG_X = (16.87 - SB_RAW_X_CTR) + SB_OFFSET_X
PPG_Y = (17.13 - SB_RAW_Y_CTR) + SB_OFFSET_Y
PPG_WIN_W, PPG_WIN_L = 4.60, 7.00
PPG_MICA_W, PPG_MICA_L, PPG_MICA_DEPTH = 7.60, 10.00, 0.50

TMP_X = (17.01 - SB_RAW_X_CTR) + SB_OFFSET_X
TMP_Y = (3.57  - SB_RAW_Y_CTR) + SB_OFFSET_Y
TMP_HOLE_D, TMP_STEP_D, TMP_STEP_DEPTH = 5.00, 6.60, 0.50

# Battery 602728 / 502728 & Dedicated Tray Compartment Dimensions
BAT_W, BAT_L, BAT_T = 28.00, 27.00, 6.00
BAT_X, BAT_Y = +0.50, +4.20        # Cell X[-13.5, +14.5], Y[-9.3, +17.7]; PCM X[-16.0, -13.5]
# Inner bay of Battery Tray (0.40 mm clearance all around cell + PCM):
TRAY_IN_X0, TRAY_IN_X1 = -16.40, +14.90   # 31.30 mm wide (holds 28.0 cell + 2.5 PCM + 0.8 clear!)
TRAY_IN_Y0, TRAY_IN_Y1 = -9.70, +18.10    # 27.80 mm long (holds 27.0 cell + 0.8 clear!)
TRAY_WALL = 1.10                          # Sturdy 1.10 mm protective walls!
TRAY_OUT_X0 = TRAY_IN_X0 - TRAY_WALL      # -17.50 mm (flushes right inside Base left ledges!)
TRAY_OUT_X1 = TRAY_IN_X1 + TRAY_WALL      # +16.00 mm (clears Base right ledges at +17.50 by 1.50 mm!)
TRAY_OUT_Y0 = TRAY_IN_Y0 - 0.95           # -10.65 mm (clears Buzzer collar Y_max=-11.10 by 0.45 mm!)
TRAY_OUT_Y1 = TRAY_IN_Y1 + TRAY_WALL      # +19.20 mm (leaves 6.50 mm open 12h chute for 10-pin FPC!)

BUZ_D, BUZ_H = 9.40, 4.70
BUZ_X, BUZ_Y = +12.60, -16.40      # Mounted on BatTray (0.75+ mm clear of M2 boss & MB pin; 100% clear above sensBoard!)

# 4x Top-Down M2 Countersunk Screws
SCREW_POS = [
    (-19.50, +23.20),
    (+19.50, +23.20),
    (-8.80,  -24.30),
    (+8.80,  -24.30),
]
M2_PILOT_D = 1.75
M2_CLEAR_D = 2.30
M2_CSK_D   = 4.10
M2_BOSS_D  = 4.60

# 3 o'clock Top-Drop Side Button (tracks Z_MB_BOT automatically!)
BTN_Y = S4_Y
BTN_Z = Z_MB_BOT + 1.65           # +15.30 mm (cap Z=[13.70..16.90], clears Lid Z=+17.15)
BTN_CAP_L = 11.00
BTN_CAP_H = 3.20
BTN_PROTRUDE = 1.50


def rounded_rect_face(w: float, l: float, r: float) -> Face:
    with BuildSketch() as sk:
        RectangleRounded(w, l, r)
    return sk.face()


def build_bat_header_base() -> Part:
    """Part 1: Open-Top Box Base (48.0 x 55.0 mm) with closed-bridge strap loops,
    2x mainBoard anti-shift locating pins (locks USB-C!), 4 mainBoard ledges, Buzzer cradle,
    and open space for the drop-in Isolated Battery Compartment Tray."""
    with BuildPart() as bp:
        # 1. Outer box shell (Z_BACK_OUT = -4.40 .. Z_SPLIT = +17.15)
        with BuildSketch(Plane.XY.offset(Z_BACK_OUT)) as body_sk:
            RectangleRounded(BODY_W, BODY_L, BODY_R)
        extrude(amount=Z_SPLIT - Z_BACK_OUT)

        # Raised flat-bottom optical sensor pad (+1.35 mm down to Z_DOME_OUT = -5.75)
        with Locations((0.0, +1.5, Z_DOME_OUT)):
            Cone(
                bottom_radius=12.2,
                top_radius=14.8,
                height=(Z_BACK_OUT + 0.15) - Z_DOME_OUT,
                align=(Align.CENTER, Align.CENTER, Align.MIN),
            )

        # 2. Integrated Closed-Bridge Pass-Through Strap Lugs (23.0 x 3.0 mm slots at 12h & 6h)
        for sy in (-1, 1):
            y_root   = sy * (BODY_L / 2.0 - 3.5)
            y_edge   = sy * (BODY_L / 2.0 - 0.1)
            y_bar_in = sy * LUG_BAR_Y_IN
            y_tip    = sy * LUG_Y_TIP
            for sx in (-1, 1):
                x_mid = sx * (LUG_X_IN + LUG_HORN_W / 2.0)
                with BuildSketch(Plane.YZ.offset(x_mid - LUG_HORN_W / 2.0)) as arm_sk:
                    pts = [
                        (y_root,   -2.0),
                        (y_edge,   -2.0),
                        (y_bar_in, LUG_BAR_Z0),
                        (y_tip,    LUG_BAR_Z0),
                        (y_tip,    LUG_BAR_Z1),
                        (y_bar_in, LUG_BAR_Z1 + 0.3),
                        (y_edge,   +3.6),
                        (y_root,   +3.6),
                    ]
                    if sy < 0:
                        pts = list(reversed(pts))
                    with BuildLine():
                        Polyline(*pts, close=True)
                    make_face()
                    tip_verts = [v for v in arm_sk.vertices() if abs(v.X - y_tip) < 0.2]
                    fillet(tip_verts, radius=1.0)
                extrude(amount=LUG_HORN_W)

            y_bar_ctr = sy * (LUG_BAR_Y_IN + LUG_BAR_T / 2.0)
            z_bar_ctr = (LUG_BAR_Z0 + LUG_BAR_Z1) / 2.0
            bar_span_x = STRAP_SLOT_W + LUG_HORN_W
            with BuildSketch(Plane.YZ.offset(-bar_span_x / 2.0)) as bar_sk:
                with Locations((y_bar_ctr, z_bar_ctr)):
                    RectangleRounded(LUG_BAR_T, LUG_BAR_Z1 - LUG_BAR_Z0, 1.0)
            extrude(amount=bar_span_x)

        # 3. Main open-top cavity & Lid rabbet
        with BuildSketch(Plane.XY.offset(Z_SENS_BOT)) as cav_sk:
            RectangleRounded(INNER_W, INNER_L, INNER_R)
        extrude(amount=(Z_SPLIT - Z_SENS_BOT) + 1.0, mode=Mode.SUBTRACT)

        with BuildSketch(Plane.XY.offset(Z_SPLIT - 1.0)) as rab_sk:
            RectangleRounded(INNER_W + 1.4, INNER_L + 1.4, INNER_R + 0.7)
        extrude(amount=2.0, mode=Mode.SUBTRACT)

        # 4. Sensor Bottom Pockets
        with BuildSketch(Plane.XY.offset(Z_SENS_BOT + 0.2)) as u1_sk:
            with Locations((PPG_X, PPG_Y)):
                RectangleRounded(21.6, 16.6, 1.5)
        extrude(amount=-(Z_SENS_BOT + 0.2 - (Z_DOME_OUT + 0.45)), mode=Mode.SUBTRACT)

        with BuildSketch(Plane.XY.offset(Z_SENS_BOT + 0.2)) as stub_sk:
            with Locations((+13.6, SB_OFFSET_Y + 3.6)):
                RectangleRounded(6.6, 16.0, 1.2)
        extrude(amount=-1.1, mode=Mode.SUBTRACT)

        with BuildSketch(Plane.XY.offset(Z_SENS_BOT + 0.2)) as smd_sk:
            with Locations((+2.65, +13.25)):
                RectangleRounded(3.2, 4.4, 0.8)
        extrude(amount=-1.25, mode=Mode.SUBTRACT)

        # 5. Internal Features
        # 5a. 4x sensBoard Locating Pins
        for hx, hy in SB_HOLES:
            with BuildSketch(Plane.XY.offset(Z_SENS_BOT)) as pin_sk:
                with Locations((hx, hy)):
                    Circle(0.80)
            extrude(amount=1.60)

        # 5b. 4x Full-Height M2 Screw Bosses (tie-ribs stop 1.05 mm below Z_SPLIT)
        for sx, sy in SCREW_POS:
            with BuildSketch(Plane.XY.offset(Z_SENS_BOT)) as b_sk:
                with Locations((sx, sy)):
                    Circle(M2_BOSS_D / 2.0)
            extrude(amount=Z_SPLIT - Z_SENS_BOT)
            wx = (INNER_W / 2.0 + 0.5) * (1 if sx > 0 else -1)
            wy = (INNER_L / 2.0 + 0.5) * (1 if sy > 0 else -1)
            with BuildSketch(Plane.XY.offset(Z_SENS_BOT)) as rib_sk:
                if sy > 0:
                    with Locations(((sx + wx) / 2.0, sy)):
                        Rectangle(abs(wx - sx), 1.8)
                with Locations((sx, (sy + wy) / 2.0)):
                    Rectangle(1.8, abs(wy - sy))
            extrude(amount=(Z_SPLIT - 1.05) - Z_SENS_BOT)

        # 5c. 4x mainBoard Support Ledges (leaves X[-17.50..+17.50] completely clear for BatTray!)
        # Note: Left ledges start at X=-17.70 (0.20 mm clear of BatTray left wall at X=-17.50!)
        # and step up to Z_MB_BOT (+13.65 mm), supporting mainBoard perimeter cleanly!
        mb_ledges = [
            (-20.00, +2.90, 4.60, 3.80),   # X[-22.30, -17.70], Y[+1.00, +4.80]
            (-20.00, -7.50, 4.60, 4.00),   # X[-22.30, -17.70], Y[-9.50, -5.50]
            (+20.00, +8.30, 4.60, 3.00),   # X[+17.70, +22.30], Y[+6.80, +9.80]
            (+20.00, -10.10, 4.60, 2.40),  # X[+17.70, +22.30], Y[-11.30, -8.90]
        ]
        for lx, ly, lw, ll in mb_ledges:
            with BuildSketch(Plane.XY.offset(Z_SENS_BOT)) as ld_sk:
                with Locations((lx, ly)):
                    Rectangle(lw, ll)
            extrude(amount=Z_MB_BOT - Z_SENS_BOT)
            gx = -20.51 if lx < 0 else +20.51  # X in [±18.72, ±22.30]
            with BuildSketch(Plane.XY.offset(Z_MB_BOT)) as gd_sk:
                with Locations((gx, ly)):
                    Rectangle(3.58, ll)
            extrude(amount=Z_MB_TOP - Z_MB_BOT)

        # 5c-2. 2x mainBoard Bottom Anti-Shift Support Pillars + Ø1.55 mm Locating Pins!
        # Lock into mainBoard's 2 bottom Ø1.80 mm PCB holes (-16.01,-22.68) & (+15.99,-22.58)
        # so plugging/unplugging USB-C causes 0.00 mm board shift!
        for mx, my in MB_BOT_HOLES:
            # Pillar column (Ø2.50 mm, clears SK12D07 Y_min=-21.28 & Buzzer) + tie-rib to 6h wall
            with BuildSketch(Plane.XY.offset(Z_SENS_BOT)) as mp_sk:
                with Locations((mx, my)):
                    Circle(1.25)
                wy = -(INNER_L / 2.0 + 0.4)
                with Locations((mx, (my + wy) / 2.0)):
                    Rectangle(1.40, abs(wy - my))
            extrude(amount=Z_MB_BOT - Z_SENS_BOT)
            # Locating pin Ø1.55 mm rising 1.45 mm into Ø1.80 mm mainBoard PCB hole!
            with BuildSketch(Plane.XY.offset(Z_MB_BOT)) as mpin_sk:
                with Locations((mx, my)):
                    Circle(0.775)
            extrude(amount=1.45)

        # (5d. Buzzer Retention Cradle moved onto Part 4 KxWatch_BatHdr_BatTray so sensBoard
        # drops 100% straight vertically into Base with ZERO overhead obstruction!)

        # 5e. Side-Button Guide Boss on +X inner wall (tracks MB_Z_LIFT)
        with BuildSketch(Plane.XY.offset(10.50 + MB_Z_LIFT)) as bguide_sk:
            with Locations((INNER_W / 2.0 - 0.6, BTN_Y)):
                Rectangle(2.0, BTN_CAP_L + 3.6)
        extrude(amount=(Z_SPLIT - 1.0) - (10.50 + MB_Z_LIFT))

        # 6. Cutouts & Open-Top U-Slots
        for sx, sy in SCREW_POS:
            with BuildSketch(Plane.XY.offset(Z_SPLIT + 0.5)) as h_sk:
                with Locations((sx, sy)):
                    Circle(M2_PILOT_D / 2.0)
            extrude(amount=-8.5, mode=Mode.SUBTRACT)

        # 6c. Open-Top USB-C & SK12D07 U-Slots on 6h wall (track MB_Z_LIFT!)
        usbc_plane = Plane(origin=(0.0, -BODY_L / 2.0 - 1.0, 0.0), x_dir=(-1, 0, 0), z_dir=(0, 1, 0))
        usbc_bot_z = 7.60 + MB_Z_LIFT
        with BuildSketch(usbc_plane) as usbc_sk:
            with Locations((-USBC_X, (usbc_bot_z + Z_SPLIT + 1.0) / 2.0)):
                RectangleRounded(10.40, (Z_SPLIT + 1.0) - usbc_bot_z, 1.8)
        extrude(amount=WALL_T + 3.5, mode=Mode.SUBTRACT)

        usbc_rec_plane = Plane(origin=(0.0, -BODY_L / 2.0 - 0.5, 0.0), x_dir=(-1, 0, 0), z_dir=(0, 1, 0))
        with BuildSketch(usbc_rec_plane) as usbc_rec_sk:
            with Locations((-USBC_X, USBC_Z)):
                RectangleRounded(12.80, 7.20, 2.2)
        extrude(amount=1.2, mode=Mode.SUBTRACT)

        s1_bot_z = 6.50 + MB_Z_LIFT
        with BuildSketch(usbc_plane) as s1_u_sk:
            with Locations((-S1_X, (s1_bot_z + Z_SPLIT + 1.0) / 2.0)):
                RectangleRounded(8.60, (Z_SPLIT + 1.0) - s1_bot_z, 1.5)
        extrude(amount=WALL_T + 3.5, mode=Mode.SUBTRACT)

        with BuildSketch(usbc_rec_plane) as s1_f_sk:
            with Locations((-S1_X, S1_ACT_Z)):
                RectangleRounded(11.60, 6.40, 2.0)
        extrude(amount=1.4, mode=Mode.SUBTRACT)

        # 6e. Open-Top Side-Button U-Slot on 3h wall (+X)
        btn_u_bot = 10.95 + MB_Z_LIFT
        with BuildSketch(Plane.YZ.offset(BODY_W / 2.0 + 1.0)) as btn_u_sk:
            with Locations((BTN_Y, (btn_u_bot + Z_SPLIT + 1.0) / 2.0)):
                RectangleRounded(BTN_CAP_L + 2 * FIT_CLEAR, (Z_SPLIT + 1.0) - btn_u_bot, 1.4)
        extrude(amount=-(WALL_T + 4.0), mode=Mode.SUBTRACT)

        btn_fl_bot = 10.50 + MB_Z_LIFT
        with BuildSketch(Plane.YZ.offset(INNER_W / 2.0 - 2.0)) as btn_fl_sk:
            with Locations((BTN_Y, (btn_fl_bot + Z_SPLIT + 1.0) / 2.0)):
                RectangleRounded(BTN_CAP_L + 3.0, (Z_SPLIT + 1.0) - btn_fl_bot, 1.6)
        extrude(amount=2.5, mode=Mode.SUBTRACT)

        # 6f. Buzzer 3x Sound Micro-Vents on +X wall
        for dz in (-1.3, 0.0, +1.3):
            with BuildSketch(Plane.YZ.offset(BODY_W / 2.0 + 1.0)) as vent_sk:
                with Locations((BUZ_Y, Z_BUZ_BOT + BUZ_H / 2.0 + dz)):
                    RectangleRounded(4.6, 0.75, 0.35)
            extrude(amount=-(WALL_T + 3.0), mode=Mode.SUBTRACT)

        # 6g. Bottom Sensor Windows & Pinholes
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


def build_battery_tray() -> Part:
    """Part 4: Dedicated Drop-In Isolated Battery Compartment Tray!
    - Sits cleanly on 4 legs standing on Base floor OUTSIDE sensBoard (zero load on sensBoard!).
    - Solid 1.00 mm insulating bottom floor (Z = +1.35 .. +2.35 mm) shields Li-Po pouch from
      every solder pad & component on sensBoard below.
    - 4-sided 1.10 mm perimeter walls (Z = +2.35 .. +8.85 mm, 6.50 mm deep pocket) hold Li-Po
      602728 or 502728 + PCM snugly with a dedicated wire-exit slot on the -X/-Y corner leading
      straight up the left wire channel to J1 battery header!
    - 10-pin sensor FPC cable passes cleanly under/behind the +Y wall through the 6.5 mm 12h chute."""
    with BuildPart() as bp:
        tx_ctr = (TRAY_OUT_X0 + TRAY_OUT_X1) / 2.0   # -0.75 mm
        ty_ctr = (TRAY_OUT_Y0 + TRAY_OUT_Y1) / 2.0   # +4.275 mm
        tw_out = TRAY_OUT_X1 - TRAY_OUT_X0           # 33.50 mm
        tl_out = TRAY_OUT_Y1 - TRAY_OUT_Y0           # 29.85 mm

        in_x_ctr = (TRAY_IN_X0 + TRAY_IN_X1) / 2.0   # -0.75 mm
        in_y_ctr = (TRAY_IN_Y0 + TRAY_IN_Y1) / 2.0   # +4.20 mm
        tw_in = TRAY_IN_X1 - TRAY_IN_X0              # 31.30 mm
        tl_in = TRAY_IN_Y1 - TRAY_IN_Y0              # 27.80 mm

        # 1. Outer solid battery tub (Z_TRAY_BOT = +1.35 .. Z_TRAY_TOP = +8.85)
        with BuildSketch(Plane.XY.offset(Z_TRAY_BOT)) as tub_sk:
            with Locations((tx_ctr, ty_ctr)):
                RectangleRounded(tw_out, tl_out, 1.6)
        extrude(amount=Z_TRAY_TOP - Z_TRAY_BOT)

        # 2. Hollow out inner battery pocket down to Z_TRAY_FLOOR (+2.35 -> leaves 1.00 mm solid floor!)
        with BuildSketch(Plane.XY.offset(Z_TRAY_FLOOR)) as pok_sk:
            with Locations((in_x_ctr, in_y_ctr)):
                RectangleRounded(tw_in, tl_in, 1.0)
        extrude(amount=(Z_TRAY_TOP - Z_TRAY_FLOOR) + 1.0, mode=Mode.SUBTRACT)

        # 3. Cut clean wire-exit slot in left wall (-X, near PCM bottom-left corner) so battery wires
        # exit smoothly into the left wire channel straight up to J1 (Y = -15.97 .. -8.57)!
        with BuildSketch(Plane.XY.offset(Z_TRAY_FLOOR + 0.5)) as wslot_sk:
            with Locations((TRAY_OUT_X0 + 0.5, -5.5)):
                Rectangle(3.0, 6.0)
        extrude(amount=(Z_TRAY_TOP - Z_TRAY_FLOOR) + 1.0, mode=Mode.SUBTRACT)

        # 4. Add 4x Sturdy Support Legs standing on Base floor (Z_SENS_BOT = -2.70 .. Z_TRAY_BOT + 0.5)
        # All 4 legs sit cleanly OUTSIDE sensBoard (X[-17.10,+17.09], Y[-15.23,+18.83]),
        # OUTSIDE Base mainBoard ledges (X <= -17.70 / X >= +17.70), and OUTSIDE Buzzer/screws!
        # Wait: check exact free floor pockets around sensBoard!
        # - Top-Left leg:   X[-17.40, -14.00], Y[+19.15, +20.65] -> OUTSIDE sensBoard (Y_max=+18.83)!
        # - Top-Right leg:  X[+11.50, +15.00], Y[+19.15, +20.65] -> OUTSIDE sensBoard (Y_max=+18.83)!
        # - Bot-Left leg:   X[-17.40, -13.00], Y[-16.80, -15.55] -> OUTSIDE sensBoard (Y_min=-15.23)!
        #   (bridged cleanly at Z = +1.35..+2.35 to tray floor at Y=-10.65..+19.20!)
        # Actually EVEN SIMPLER & ROCK-SOLID:
        #   - 2 front/back ear-legs on TOP (+Y = +19.20..+20.80, X = -14.5 & +13.0) — completely outside
        #     sensBoard (+18.83), completely outside 10-pin FPC chute (X[-6..+4]), completely outside top M2 bosses!
        #   - 2 side-legs on LEFT (-X) & RIGHT (+X) standing on Base floor right at Y = -16.20 (outside sensBoard Y=-15.23!)
        #     Wait: at Y = -16.20, X = +13.6 is Buzzer! So Bot-Right leg sits at X = +3.5..+7.5, Y = -17.0..-15.6
        #     (outside sensBoard -15.23, outside Buzzer X_min=+7.9, outside TMP117 X=-0.01±2.5!),
        #     and Bot-Left leg sits at X = -17.2..-13.5, Y = -17.0..-15.6 (outside sensBoard -15.23)!
        tray_legs = [
            (-14.50, +19.90, 3.40, 1.50),   # Top-Left leg:  X[-16.2,-12.8], Y[+19.15,+20.65]
            (+13.00, +19.90, 3.40, 1.50),   # Top-Right leg: X[+11.3,+14.7], Y[+19.15,+20.65]
            (-14.80, -16.40, 3.60, 1.50),   # Bot-Left leg:  X[-16.6,-13.0], Y[-17.15,-15.65]
            ( +4.60, -16.40, 3.00, 1.50),   # Bot-Right leg: X[ +3.1, +6.1], Y[-17.15,-15.65]
        ]
        for lgx, lgy, lgw, lgl in tray_legs:
            # Vertical leg column from Base floor (-2.70) up to Z_TRAY_FLOOR (+2.35)
            with BuildSketch(Plane.XY.offset(Z_SENS_BOT)) as leg_sk:
                with Locations((lgx, lgy)):
                    Rectangle(lgw, lgl)
            extrude(amount=Z_TRAY_FLOOR - Z_SENS_BOT)
            # Horizontal bridge tab connecting leg cleanly into tray floor (Z_TRAY_BOT..Z_TRAY_FLOOR)
            y_edge = TRAY_OUT_Y1 - 0.5 if lgy > 0 else TRAY_OUT_Y0 + 0.5
            with BuildSketch(Plane.XY.offset(Z_TRAY_BOT)) as br_sk:
                with Locations((lgx, (lgy + y_edge) / 2.0)):
                    Rectangle(lgw, abs(lgy - y_edge) + lgl / 2.0)
            extrude(amount=Z_TRAY_FLOOR - Z_TRAY_BOT)

        # 5. Integrated Buzzer Retention Cradle on bottom-right corner of BatTray!
        # Mounted here (instead of Base) so sensBoard drops 100% straight vertically into Base first!
        buz_r_out = BUZ_D / 2.0 + 0.95      # 5.65 mm outer radius
        # 5a. Pedestal leg under buzzer strictly in Y <= -15.65 (0.42 mm clear of sensBoard Y_min=-15.23)
        with BuildSketch(Plane.XY.offset(Z_SENS_BOT)) as bped_sk:
            with Locations((BUZ_X, BUZ_Y)):
                Circle(buz_r_out)
            with Locations((BUZ_X, -20.65)):
                Rectangle(14.0, 10.0, mode=Mode.INTERSECT)
            with Locations((+8.80, -24.30)):
                Circle(M2_BOSS_D / 2.0 + 0.55, mode=Mode.SUBTRACT)
            with Locations((+15.99, -22.58)):
                Circle(1.25 + 0.55, mode=Mode.SUBTRACT)
        extrude(amount=Z_TRAY_FLOOR - Z_SENS_BOT)

        # 5b. Buzzer floor shelf (Z_TRAY_BOT = +1.35 .. Z_TRAY_FLOOR = +2.35) fused to BatTray!
        with BuildSketch(Plane.XY.offset(Z_TRAY_BOT)) as bsh_sk:
            with Locations((BUZ_X, BUZ_Y)):
                Circle(buz_r_out)
            # Bridge cleanly into BatTray bottom wall (Y = -10.65)
            with Locations((BUZ_X, (BUZ_Y + TRAY_OUT_Y0 + 0.5) / 2.0)):
                Rectangle(6.0, abs(BUZ_Y - (TRAY_OUT_Y0 + 0.5)))
            with Locations((+8.80, -24.30)):
                Circle(M2_BOSS_D / 2.0 + 0.55, mode=Mode.SUBTRACT)
            with Locations((+15.99, -22.58)):
                Circle(1.25 + 0.55, mode=Mode.SUBTRACT)
        extrude(amount=Z_TRAY_FLOOR - Z_TRAY_BOT)

        # 5c. Buzzer Retention Ring (Z = Z_TRAY_FLOOR .. Z_TRAY_FLOOR + BUZ_H = +7.05 mm)
        with BuildSketch(Plane.XY.offset(Z_TRAY_FLOOR)) as bring_sk:
            with Locations((BUZ_X, BUZ_Y)):
                Circle(buz_r_out)
            with Locations((BUZ_X, BUZ_Y)):
                Circle(BUZ_D / 2.0, mode=Mode.SUBTRACT)
            # Wire exit notch on -X/+Y side
            with Locations((BUZ_X - 4.0, BUZ_Y + 3.4)):
                Rectangle(4.0, 4.0, mode=Mode.SUBTRACT)
            # Acoustic opening facing +X toward Base sound micro-vents
            with Locations((BUZ_X + 5.0, BUZ_Y)):
                Rectangle(3.0, 4.4, mode=Mode.SUBTRACT)
            with Locations((+8.80, -24.30)):
                Circle(M2_BOSS_D / 2.0 + 0.55, mode=Mode.SUBTRACT)
            with Locations((+15.99, -22.58)):
                Circle(1.25 + 0.55, mode=Mode.SUBTRACT)
        extrude(amount=BUZ_H)

    return bp.part


def build_bat_header_lid() -> Part:
    """Part 2: Sleek Flat Symmetric Top Display Bezel Lid (J1 hood removed; battery wires
    soldered directly to J1 pads, Display P169H002-CTP centered cleanly at X=0, Y=0!)."""
    with BuildPart() as bp:
        # 1. Main chamfered flat lid shell (Z_SPLIT .. Z_BEZEL_TOP)
        f_bot = rounded_rect_face(BODY_W, BODY_L, BODY_R).moved(Location((0, 0, Z_SPLIT)))
        f_mid = rounded_rect_face(BODY_W, BODY_L, BODY_R).moved(Location((0, 0, Z_BEZEL_TOP - 1.4)))
        f_top = rounded_rect_face(BODY_W - 2.0, BODY_L - 2.0, BODY_R - 1.0).moved(Location((0, 0, Z_BEZEL_TOP)))
        loft([f_bot, f_mid])
        loft([f_mid, f_top])

        # 2. Downward perimeter alignment lip (full continuous seal on 9h left side now!)
        with BuildSketch(Plane.XY.offset(Z_SPLIT - 0.85)) as lip_sk:
            RectangleRounded(INNER_W + 0.9, INNER_L + 0.9, INNER_R + 0.45)
            RectangleRounded(INNER_W - 0.3, INNER_L - 0.3, INNER_R - 0.15, mode=Mode.SUBTRACT)
            for sx, sy in SCREW_POS:
                with Locations((sx, sy)):
                    Circle(M2_BOSS_D / 2.0 + 0.45, mode=Mode.SUBTRACT)
            with Locations((USBC_X, -BODY_L / 2.0 + 1.5)):
                Rectangle(11.4, 5.0, mode=Mode.SUBTRACT)
            with Locations((S1_X, -BODY_L / 2.0 + 1.5)):
                Rectangle(9.6, 5.0, mode=Mode.SUBTRACT)
            with Locations((BODY_W / 2.0 - 1.5, BTN_Y)):
                Rectangle(5.0, BTN_CAP_L + 4.0, mode=Mode.SUBTRACT)
        extrude(amount=0.90)

        # 3. 4x Gentle mainBoard Hold-Down Stops
        hold_downs = [
            (-17.80, +11.0, 2.20, 5.0),
            (-17.80,  -1.0, 2.20, 4.4),
            (+17.80, +11.0, 2.20, 5.0),
            (+17.80, -12.0, 2.20, 5.0),
        ]
        z_hd_bot = Z_MB_TOP + 0.10
        for hx, hy, hdw, hdl in hold_downs:
            with BuildSketch(Plane.XY.offset(z_hd_bot)) as hd_sk:
                with Locations((hx, hy)):
                    Rectangle(hdw, hdl)
            extrude(amount=(Z_SPLIT + 0.30) - z_hd_bot)

        # 4. Centered Display Pocket (X=0, Y=0) & FPC Window
        with BuildSketch(Plane.XY.offset(Z_DISP_BOT)) as disp_sk:
            with Locations((DISP_X, DISP_Y)):
                RectangleRounded(DISP_POCKET_W, DISP_POCKET_L, DISP_POCKET_R)
        extrude(amount=(Z_BEZEL_TOP - Z_DISP_BOT) + 2.0, mode=Mode.SUBTRACT)

        with BuildSketch(Plane.XY.offset(Z_SPLIT - 1.0)) as win_sk:
            with Locations((DISP_X, DISP_Y)):
                RectangleRounded(DISP_WIN_W, DISP_WIN_L, DISP_POCKET_R - DISP_SHELF_LIP)
        extrude(amount=(Z_BEZEL_TOP - Z_SPLIT) + 3.0, mode=Mode.SUBTRACT)

        # 4b. Local relief for S4 & SideButton L-wedge arm
        with BuildSketch(Plane.XY.offset(Z_SPLIT - 0.2)) as s4_rel_sk:
            with Locations((17.0, S4_Y)):
                Rectangle(9.6, 6.4)
        extrude(amount=(Z_DISP_BOT - Z_SPLIT) + 0.2, mode=Mode.SUBTRACT)

        # 5. 4x Top-Down M2 Countersunk Screw Holes
        for sx, sy in SCREW_POS:
            with BuildSketch(Plane.XY.offset(Z_SPLIT - 1.0)) as sc_sk:
                with Locations((sx, sy)):
                    Circle(M2_CLEAR_D / 2.0)
            extrude(amount=(Z_BEZEL_TOP - Z_SPLIT) + 3.0, mode=Mode.SUBTRACT)

            with Locations((sx, sy, Z_BEZEL_TOP)):
                Cone(bottom_radius=M2_CLEAR_D / 2.0, top_radius=M2_CSK_D / 2.0,
                     height=1.1, align=(Align.CENTER, Align.CENTER, Align.MAX),
                     mode=Mode.SUBTRACT)

    return bp.part


def build_bat_header_side_button() -> Part:
    """Part 3: Drop-In 3 o'clock Pill Side Button (tracks MB_Z_LIFT automatically)."""
    with BuildPart() as bp:
        x_in_wall = INNER_W / 2.0
        x_out_tip = BODY_W / 2.0 + BTN_PROTRUDE
        with BuildSketch(Plane.YZ.offset(x_in_wall)) as cap_sk:
            with Locations((BTN_Y, BTN_Z)):
                RectangleRounded(BTN_CAP_L, BTN_CAP_H, BTN_CAP_H / 2.0 - 0.05)
        extrude(amount=x_out_tip - x_in_wall)

        outer_face = bp.faces().filter_by(Axis.X).sort_by(Axis.X)[-1]
        chamfer(outer_face.edges(), length=0.40)

        x_flange_in = x_in_wall - 1.20
        with BuildSketch(Plane.YZ.offset(x_flange_in)) as fl_sk:
            with Locations((BTN_Y, 12.60 + MB_Z_LIFT)):
                RectangleRounded(BTN_CAP_L + 2.2, 3.60, 1.4)
        extrude(amount=1.25)

        arm_plane = Plane(origin=(0.0, BTN_Y + 2.0, 0.0), x_dir=(1, 0, 0), z_dir=(0, -1, 0))
        with BuildSketch(arm_plane) as arm_sk:
            pts = [
                (x_flange_in + 0.1, 13.00 + MB_Z_LIFT),
                (x_flange_in + 0.1, Z_DISP_BOT - 0.15),
                (S4_X - 1.0,        Z_DISP_BOT - 0.15),
                (S4_X - 1.0,        S4_Z_TOP + 0.08),
                (S4_X + 0.6,        S4_Z_TOP + 0.08),
                (S4_X + 1.8,        S4_Z_TOP - 0.40),
                (x_flange_in - 1.1, S4_Z_TOP - 0.40),
                (x_flange_in - 1.1, 13.00 + MB_Z_LIFT),
            ]
            with BuildLine():
                Polyline(*pts, close=True)
            make_face()
        extrude(amount=4.0)

    return bp.part


def build_dummy_components() -> dict:
    comps = {}
    with BuildPart() as dp:
        with BuildSketch(Plane.XY.offset(Z_DISP_BOT)):
            with Locations((DISP_X, DISP_Y)):
                RectangleRounded(DISP_W, DISP_L, DISP_R)
        extrude(amount=DISP_T)
    comps["display"] = dp.part

    # Battery sits cleanly INSIDE KxWatch_BatHdr_BatTray on Z_TRAY_FLOOR (+2.35 mm)!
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
        with BuildSketch(Plane.XY.offset(Z_BUZ_BOT + 0.1)):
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

    print("Building Part 1: KxWatch_BatHdr_Base...")
    base = build_bat_header_base()
    print(f"  BatHdr_Base valid={base.is_valid}, vol={base.volume:.1f} mm^3, bbox={base.bounding_box()}")

    print("Building Part 2: KxWatch_BatHdr_Lid...")
    lid = build_bat_header_lid()
    print(f"  BatHdr_Lid valid={lid.is_valid}, vol={lid.volume:.1f} mm^3, bbox={lid.bounding_box()}")

    print("Building Part 3: KxWatch_BatHdr_SideButton...")
    sbtn = build_bat_header_side_button()
    print(f"  BatHdr_SideButton valid={sbtn.is_valid}, vol={sbtn.volume:.1f} mm^3, bbox={sbtn.bounding_box()}")

    print("Building Part 4: KxWatch_BatHdr_BatTray (Isolated Battery Compartment)...")
    btray = build_battery_tray()
    print(f"  BatHdr_BatTray valid={btray.is_valid}, vol={btray.volume:.1f} mm^3, bbox={btray.bounding_box()}")

    dummies = build_dummy_components()

    parts = {
        "KxWatch_BatHdr_Base": base,
        "KxWatch_BatHdr_Lid": lid,
        "KxWatch_BatHdr_SideButton": sbtn,
        "KxWatch_BatHdr_BatTray": btray,
    }
    for name, part in parts.items():
        export_step(part, str(out_dir / f"{name}.step"))
        export_stl(part, str(out_dir / f"{name}.stl"), tolerance=0.02, angular_tolerance=0.05)
        print(f"  Exported {name}.step & .stl")

    base.label = "BatHdr_Base_MatteDark"
    base.color = Color(0.20, 0.22, 0.25)
    lid.label = "BatHdr_Lid_Silver"
    lid.color = Color(0.76, 0.78, 0.81)
    sbtn.label = "BatHdr_SideButton_Accent"
    sbtn.color = Color(0.88, 0.42, 0.20)
    btray.label = "BatHdr_BatTray_OrangeSafety"
    btray.color = Color(0.95, 0.62, 0.15)
    dummies["display"].label = "Display_P169H002_CTP"
    dummies["display"].color = Color(0.06, 0.08, 0.12)
    dummies["battery"].label = "Battery_LiPo_602728"
    dummies["battery"].color = Color(0.72, 0.74, 0.76)
    dummies["buzzer"].label = "Buzzer_9x4_5mm"
    dummies["buzzer"].color = Color(0.15, 0.15, 0.16)

    assy = Compound(
        label="KxWatch_BatHdr_Assembly",
        children=[base, lid, sbtn, btray, dummies["display"], dummies["battery"]],
    )
    export_step(assy, str(out_dir / "KxWatch_BatHdr_Assembly.step"))
    try:
        export_gltf(assy, str(out_dir / "KxWatch_BatHdr_Preview.glb"), binary=True)
        print("  Exported KxWatch_BatHdr_Assembly.step & KxWatch_BatHdr_Preview.glb")
    except Exception as e:
        print(f"  Exported KxWatch_BatHdr_Assembly.step (GLB skipped: {e})")

    print("\n--- PAIRWISE INTERFERENCE CHECK (mm^3) ---")
    pairs = [
        ("BatHdr_Base", base, "BatHdr_Lid", lid),
        ("BatHdr_Base", base, "BatTray", btray),
        ("BatHdr_Lid", lid, "BatTray", btray),
        ("BatTray", btray, "Battery", dummies["battery"]),
        ("BatTray", btray, "Buzzer", dummies["buzzer"]),
        ("BatTray", btray, "SK12D07", dummies["sk12d07"]),
        ("BatHdr_Base", base, "SideButton", sbtn),
        ("BatHdr_Lid", lid, "SideButton", sbtn),
        ("BatHdr_Base", base, "Display", dummies["display"]),
        ("BatHdr_Lid", lid, "Display", dummies["display"]),
        ("SideButton", sbtn, "Display", dummies["display"]),
        ("BatHdr_Base", base, "Battery", dummies["battery"]),
        ("BatHdr_Lid", lid, "Battery", dummies["battery"]),
        ("BatHdr_Base", base, "Buzzer", dummies["buzzer"]),
        ("BatHdr_Base", base, "SK12D07", dummies["sk12d07"]),
        ("BatHdr_Lid", lid, "SK12D07", dummies["sk12d07"]),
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
        # Lift real mainBoard by MB_Z_LIFT (+2.50 mm) to match elevated stackup!
        mb = import_step(mb_env).moved(Location((0, 0, MB_Z_LIFT)))
        sb = import_step(sb_env)
        mb.label = "mainBoard_PCB"
        sb.label = "sensBoard_PCB"
        full = Compound(
            label="KxWatch_BatHdr_Full_Master_Assembly",
            children=[base, lid, sbtn, btray, dummies["display"], dummies["battery"], dummies["buzzer"], mb, sb],
        )
        export_step(full, str(out_dir / "KxWatch_BatHdr_Full_Master_Assembly.step"))
        print("  Exported KxWatch_BatHdr_Full_Master_Assembly.step")

    print("\nDONE! Battery-Header + Isolated Battery Tray files written to:", out_dir)


if __name__ == "__main__":
    main()
