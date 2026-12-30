#!/usr/bin/env python3
"""FM4's upgrade tree for a ported car (the FM2023 cars): the upgrade rows FM4's own cars carry above
their stock parts, made from the port's own stock rows by the rules FM4's 679 cars follow and, where a value is
chosen per car, from a template FM4 car of the same kind.  Stdlib only; used by fm23car.py.

    upgrade_tree(f, rows, ids, rep, engine_template=..., body_template=..., ...)
        adds performance upgrade rows (engine, drivetrain, platform, tyres, rims) to `rows`
    kit_rows(f, rows, ids, kits, rep)
        adds FM4 body-kit rows (front / rear bumper, side skirts, rear wing, the roll cage's race chassis) for
        the visual kits the model carries

The rules, read off FM4's database (disc 1 + title update + packs, 679 cars;
evidence and the knowledge base forza\\fm4-car-porting-rules.md "Upgrade rows"):

- Levels.  A car's upgrade rows of a category are every level above its stock part's level up to 3 (race): intake
  stock 0 / 1 / 2 / 3 -> upgrades at 1-3 / 2-3 / 3 / none on 272 / 168 / 96 / 141 engines, the same in every
  table.  Tyre widths, rim sizes, compounds and body kits have their own counts.
- Stock level from the value where FM4 ties them: brakes GameFrictionScaleBraking 1.0 / 1.0025 / 1.005 / 1.01 =
  0 / 1 / 2 / 3.  FM4's transmissions are tied the same way (GearShiftTime 0.2 / 0.16 / 0.11 / 0.05 = level 0-3,
  679 of 679), but the game's PI depends on the gearbox's level (the NSX at level 2: 0.586442 against 0.589010
  at level 0, its ratings identical), so a port's stock gearbox keeps its level and a level slower than it is
  left out.  Engine-part and chassis levels do not move the PI (bisect runs).
- Engine gains (TorqueScale - 1 of intake, exhaust, fuel, ignition, manifold, valves, pistons, oil cooling,
  displacement) are one per-engine scale K times a fixed table by part, level and stock level (e.g. exhaust =
  1.6 x intake at race level, L3 / L2 of intake = 1.531 from stock 1, on every engine): a template engine's
  rows at the same stock levels carry FM4's K for an engine of that kind, so they are taken as they are.
- Turbo upgrades: every column follows MaxScale M as the stock rows do (RobScale (3M + 1) / 4M, MinScale
  1.025 - 0.1 M, MomentInertia 20 M - 10, PowerMaxScale 160 M - 110); level 2 = stock + 0.6 (race - stock) on
  all 756 twin-turbo rows; the race M is chosen per car (the template's).  A positive-displacement supercharger
  (List_UpgradeEngineDSC) the same on M = ZeroRPMScale = RedlineRPMScale (all 29 stock DSC engines).  Intercooler MaxScaleScale by stock
  level: from 0: 1.02 / 1.05 / 1.09, from 1: 1.025 / 1.06, from 2: 1.03 (mass 20 / 27 / 35, 7 / 15, 8 kg).
- Steps above stock: clutch times x 0.9 / 0.8 / 0.75, flywheel inertia x 0.9 / 0.75 / 0.5, driveline x 0.9 /
  0.8 / 0.7, gearbox inertia x 0.9 / 0.8 / 0.7; gearbox shift time 0.16 / 0.11 / 0.05 by level; the race
  gearbox is one 6-speed (2.89, 1.99, 1.51, 1.2, 1.0, 0.85, final 3.3) on all 560 race rows, reverse kept.
- Race springs / anti-roll bars: adjustable 20-150 / 1-12 / 1-12 and 1-40 on every race row (Def per car);
  sport springs fixed (Min = Max = Def).  Ride heights: the template's upgrade / stock ratio of the port's stock
  height (FM4's street 0.95, sport 0.89, race Min 0.72 / Def 0.775 / Max 1.0 of stock, medians of 167 / 449 / 522
  rows), none under the port's ride floor (ride_floor: the tyre top kept under the arch lip).  Weight: CMHeight -0.008 per level (536 of 540), CMBackFront 0.0075 per
  level toward 0.5, Mass a per-car fraction.  Race chassis (the roll cage, PartsStringID 136 'cagerace'):
  friction 1.0, MassDiff 0.01467 x the car's mass from stock level 2 (103 of 103), price = the car's race
  anti-roll bar price (458 of 458).
- Tyre widths +10 mm a level, 0.54 kg a level, price 20 x (width - 135); rim sizes +1 inch a level, 1.36 kg a
  level, price 200 x inches - 1600 (95-99 %).
- Body kits: the model's part names come from List_PartsStrings (bumperFb = 2, BumperFRace = 27, Wingb = 56,
  WingRace = 81, SkirtLb,SkirtRb = 83 ...); FM4 shows the part of the selected row and hides the others.
  Per level FM4's kits are fixed: front bumper L1 / L2 / L3 mass 1 / 2 / 2, DragScale 0.995 / 0.992 / 0.99,
  WindInstabilityScale 0.99 / 0.95 / 0.9, price 600 / 1200 / 3000, aero = stock / +20 lb / race; rear wing
  1 / 2 / 4, 0.995 / 0.992 / 0.99, 0.99 / 0.95 / 0.9, 500 / 1000 / 2500, aero = stock / +50 lb / race; side
  skirts L1 mass 0.002 x the car's mass, 0.99 / 0.99, 500.  Race aero from the stock downforce S (kg):
  front Downforce0 / 1 = 0.75 S + 22.6786 / 1.25 S + 45.3592, drag 10 / 20; wing 0.75 S + 34.0194 /
  1.25 S + 90.7185, drag 20 / 45 (the R8, GT-R, MP4-12C, and the shared rows 4 / 8 at S = 0).
- Part makers (ManufacturerID / ManufacturerId: List_PartManufacturer; the shop titles a non-stock part with
  its maker's name and logo).  Performance rows carry the car's own make as a part maker on every table that
  has one (exhaust 487 of 535 rows, springs 1,073 of 1,138, clutch 480 of 531, race chassis 423 of 465; the
  rest 0, and no tuner or other car maker anywhere except Holden's HSV Performance, Holden having no part maker
  of its own name); weight reduction, transmission and tyre compound rows are 0 (all but 4 of 5,005).  Body
  kits: race level (3) and the race hoods (PartsStrings 132 / 133) are Forza Motorsport 4 (492: 538 of 543 race
  bumpers, 528 of 534 race wings, 112 of 112 race hoods); street / sport kits carry a tuner (Bomex, Kaminari,
  C-West ...) or the car's own make (79 of 451 front L1), the factory options (level 4) the car's own make (31
  of 31 bumpers, 58 of 59 wings).  A port's kits are its source game's own designs, not a tuner's, so its
  street / sport kits take the car's own make.  The car's part maker is read off FM4's own cars of the make
  (part_maker).  List_UpgradeEngine / List_UpgradeDrivetrain carry the car's make id (List_CarMake), not a
  part maker.
"""
import math
from collections import OrderedDict

# steps above the stock level -> factor (FM4's rows; module doc)
STEP_CLUTCH = {1: 0.9, 2: 0.8, 3: 0.75}
STEP_FLYWHEEL = {1: 0.9, 2: 0.75, 3: 0.5}
STEP_DRIVELINE = {1: 0.9, 2: 0.8, 3: 0.7}
STEP_GEARBOX = {1: 0.9, 2: 0.8, 3: 0.7}
SHIFT_TIME = {0: 0.2, 1: 0.16, 2: 0.11, 3: 0.05}
BRAKE_FRICTION = {0: 1.0, 1: 1.0025, 2: 1.005, 3: 1.01}
RACE_GEARBOX = {"FinalDriveRatio": 3.3, "NumGears": 7, "GearRatio1": 2.89, "GearRatio2": 1.99, "GearRatio3": 1.51,
                "GearRatio4": 1.2, "GearRatio5": 1.0, "GearRatio6": 0.85, "GearRatio7": -1.0, "GearRatio8": -1.0}
INTERCOOLER = {0: {1: (1.02, 20.0), 2: (1.05, 27.0), 3: (1.09, 35.0)}, 1: {2: (1.025, 7.0), 3: (1.06, 15.0)},
               2: {3: (1.03, 8.0)}}
TURBO_TABLES = ("List_UpgradeEngineTurboSingle", "List_UpgradeEngineTurboTwin", "List_UpgradeEngineTurboQuad")
GAIN_TABLES = ("List_UpgradeEngineIntake", "List_UpgradeEngineExhaust", "List_UpgradeEngineFuelSystem",
               "List_UpgradeEngineIgnition", "List_UpgradeEngineManifold", "List_UpgradeEngineValves",
               "List_UpgradeEnginePistonsCompression", "List_UpgradeEngineOilCooling")
RACE_SPRINGS = {"SpringRate": (20.0, 150.0), "DampenBumpRate": (1.0, 12.0), "DampenReboundRate": (1.0, 12.0)}
RACE_BAR = (1.0, 40.0)
CHASSIS_RACE_MASS = {0: 0.044, 1: 0.044 * 2 / 3, 2: 0.044 / 3}     # x the car's mass (239 / 123 / 103 rows)
LB = 0.45359237
# body kits per level: (MassDiff, DragScale, WindInstabilityScale, Price, shared aero id when the stock aero is
# a shared zero row)
FRONT_KIT = {1: (1.0, 0.995, 0.99, 600, 2), 2: (2.0, 0.992, 0.95, 1200, 3), 3: (2.0, 0.99, 0.9, 3000, 4)}
WING_KIT = {1: (1.0, 0.995, 0.99, 500, 6), 2: (2.0, 0.992, 0.95, 1000, 7), 3: (4.0, 0.99, 0.9, 2500, 8)}
REAR_KIT = {1: (1.0, 0.99, 0.99, 600, (0.0, 0.0)), 2: (2.0, 0.99, 0.95, 1200, (5.0, 10.0)),
            3: (4.0, 0.99, 0.9, 2400, (12.0, 24.0))}
FORZA_MAKER = 492                    # List_PartManufacturer 492: FM4's race kits (538 of 543 race bumpers)
# upgrade tables whose rows carry no maker (0 on 1,443 of 1,444 weight, 1,376 of 1,379 transmission and 2,182 of
# 2,182 tyre-compound upgrade rows); every other performance row carries the car's own part maker
NO_MAKER_TABLES = ("List_UpgradeCarBodyWeight", "List_UpgradeDrivetrainTransmission", "List_UpgradeTireCompound")
RACE_HOODS = (132, 133)              # hoodPSrace / hoodCIrace: maker 492 on all 112 FM4 rows
# Ordinal-keyed performance tables FM4 fills with the car's own part maker (part_maker reads them)
OWN_MAKER_PROBE = ("List_UpgradeSpringDamper", "List_UpgradeBrakes", "List_UpgradeAntiSwayFront",
                   "List_UpgradeAntiSwayRear")
# PartsStrings: part name -> List_PartsStrings id
SLOTS = {"front_bumper": ("List_UpgradeCarBodyFrontBumper", "bumperF", 1, 27),
         "rear_bumper": ("List_UpgradeCarBodyRearBumper", "bumperR", 28, 54),
         "rear_wing": ("List_UpgradeRearWing", "wing", 55, 81),
         "side_skirt": ("List_UpgradeCarBodySideSkirt", "skirt", 82, None),
         "hood": ("List_UpgradeCarBodyHood", "hood", 108, None)}


class UpgradeError(Exception):
    pass


def cols_of(f, t):
    return [r[1] for r in f.execute(f"PRAGMA table_info([{t}])")]


def key_col(cols):
    low = {c.lower(): c for c in cols}
    for k in ("engineid", "drivetrainid", "carbodyid", "ordinal"):
        if k in low:
            return low[k]
    return None


def kind_of(col):
    return {"engineid": "engine", "drivetrainid": "drivetrain", "carbodyid": "carbody", "ordinal": "car"}[col.lower()]


def stock_and_upgrades(rs, kcol, key):
    mine = [r for r in rs if r[kcol] == key]
    st = [r for r in mine if r["IsStock"] == 1]
    return (st[0] if st else None), {r["Level"]: r for r in mine if r["IsStock"] == 0}


def template_rows(f, media):
    import hzcar_db
    cid = f.execute("SELECT Id FROM Data_Car WHERE MediaName=?", (media,)).fetchone()
    if not cid:
        raise UpgradeError(f"upgrade template {media} is not an FM4 car")
    cid = cid[0]
    rows, _ = hzcar_db.collect(f, cid, hzcar_db.fm4_levels(f))
    ids = {"car": cid,
           "carbody": f.execute("SELECT CarBodyID FROM List_UpgradeCarBody WHERE Ordinal=? AND IsStock=1", (cid,)).fetchone()[0],
           "engine": f.execute("SELECT EngineID FROM List_UpgradeEngine WHERE Ordinal=? AND IsStock=1", (cid,)).fetchone()[0],
           "drivetrain": f.execute("SELECT DrivetrainID FROM List_UpgradeDrivetrain WHERE Ordinal=? AND IsStock=1", (cid,)).fetchone()[0]}
    return rows, ids


def curve_row(rows, cid):
    got = [r for r in rows.get("List_TorqueCurve", []) if r["TorqueCurveID"] == cid]
    return got[0] if got else None


def curve_at(tc, cam, rpm):
    """N m of a List_TorqueCurve row (TorqueScale x v_i, v_i every TorqueCurveMaxRPM / (n - 1) rpm) at rpm,
    linear between entries; the last entry (FM4's end marker, -2.63) is not used."""
    n = int(cam["NumRPMEntriesArray"])
    step = cam["TorqueCurveMaxRPM"] / (n - 1)
    x = max(0.0, min(rpm / step, n - 2.0))
    i = min(int(x), n - 3)
    a, b = tc[f"v{i}"], tc[f"v{i + 1}"]
    return tc["TorqueScale"] * (a + (b - a) * (x - i))


def part_maker(f, make_id, override=None):
    """(List_PartManufacturer id, why) of a car make: `override` when given, else the maker FM4's own cars of
    that make carry on their performance upgrade rows (the commonest one other than 0 / 492; Acura 1 -> 99)."""
    if override is not None:
        if not f.execute("SELECT 1 FROM List_PartManufacturer WHERE Id=?", (int(override),)).fetchone():
            raise UpgradeError(f"part maker {override} is not in List_PartManufacturer")
        return int(override), "the registry's part_maker"
    count = {}
    for t in OWN_MAKER_PROBE:
        for (m,) in f.execute(f"SELECT u.ManufacturerID FROM [{t}] u JOIN Data_Car d ON d.Id = u.Ordinal "
                              f"WHERE d.MakeID = ? AND u.IsStock = 0 AND u.ManufacturerID NOT IN (0, {FORZA_MAKER})",
                              (make_id,)):
            count[m] = count.get(m, 0) + 1
    if not count:
        raise UpgradeError(f"make {make_id}: no FM4 car of this make carries a part maker; set the registry's "
                           f"part_maker (a List_PartManufacturer id)")
    best = max(count, key=count.get)
    return best, (f"FM4's own make-{make_id} cars' performance rows ({count[best]} of "
                  f"{sum(count.values())} rows with a maker)")


def set_makers(added, maker):
    """The part maker on added performance rows: none on FM4's maker-less tables, the car's own elsewhere."""
    for t, rs in added.items():
        if not t.startswith("List_Upgrade"):
            continue
        for r in rs:
            for c in r:
                if c.lower() == "manufacturerid":
                    r[c] = 0 if t in NO_MAKER_TABLES else maker


def _new_id(f, rows, t, pk, value):
    import hzcar_db
    taken = {r[pk] for r in rows.get(t, [])}
    if value in taken or hzcar_db.fm4_row_by_pk(f, t, pk, value) is not None:
        raise UpgradeError(f"{t} {pk} {value} is taken")
    return value


def upgrade_tree(f, rows, ids, rep, engine_template, body_template, rim_steps=None, tyre_steps=None,
                 race_chassis=False, lhd=True, maker=None, supercharger_template=None, ride_floor=None,
                 transmission=None):
    """Performance upgrade rows over the port's stock rows (`rows`: table -> [row dict], stock parts only, ids
    renumbered).  ids: car / carbody / engine / drivetrain of the port.  engine_template: FM4 car whose engine-
    keyed rows decide the engine's stock levels, gains and race turbo; body_template: FM4 car (normally the
    physics donor) whose drivetrain- and body-keyed rows decide those categories' levels and per-car ratios.
    rim_steps / tyre_steps: numbers of rim-size / tyre-width levels (default: the body template's).  race_chassis:
    offer FM4's race chassis (the roll cage) - the stock chassis is called level 2 with its values unchanged.
    maker: the car's own part maker (part_maker) for every added row (none on weight, transmission and tyre
    compound, as FM4's); None keeps the templates' makers.  supercharger_template: FM4 car with a stock positive-
    displacement supercharger whose race row sets the race boost of a port's stock DSC (default: engine_template).
    ride_floor: {"Front" / "Rear": metres or None} the lowest ride height an upgrade spring may set (fm23car's
    ride_floor: max lowering keeps the tyre under the arch lip); None leaves the template's ratios as they are.
    transmission: {level: {column: value}} over the gearbox rows' own (a sport box quicker than a stock one that
    already shifts in the sport level's time; its price).
    Returns {table: [rows added]}."""
    et_rows, et = template_rows(f, engine_template)
    bt_rows, bt = template_rows(f, body_template)
    added = OrderedDict()
    notes = []

    def add(t, r):
        rows.setdefault(t, []).append(r)
        added.setdefault(t, []).append(r)

    def ours(t):
        rs = rows.get(t) or []
        st = [r for r in rs if r.get("IsStock") == 1]
        if len(st) != 1:
            return None
        return st[0]

    def new_row(t, stock, level, key_value, extra=None):
        r = OrderedDict(stock)
        r["Id"] = _new_id(f, rows, t, "Id", key_value * 1000 + level)
        r["Level"] = level
        r["IsStock"] = 0
        if extra:
            r.update(extra)
        return r

    # an added part's WeightDistDiff moves weight toward the engine: positive on every front-engined car's engine
    # upgrade rows, negative on every mid- / rear-engined car's (intercooler 1,092 / 275, turbo 465 / 208, oil
    # cooling 1,037 / 142 rows, none the other way)
    front = rows["Data_Car"][0]["EnginePlacementID"] == 1

    def common(r, tr):
        """maker, price, mass of a template row of the same level"""
        for c in ("ManufacturerID", "ManufacturerId", "Price", "MassDiff", "WeightDistDiff", "PartsStringID"):
            if c in r and tr is not None and c in tr:
                r[c] = tr[c]
        if r.get("WeightDistDiff"):
            r["WeightDistDiff"] = abs(r["WeightDistDiff"]) * (1 if front else -1)

    # ------------------------------------------------------------------ engine
    eid = ids["engine"]
    for t in GAIN_TABLES + ("List_UpgradeEngineDisplacement", "List_UpgradeEngineFlywheel"):
        st = ours(t)
        if st is None:
            continue
        tst, tup = stock_and_upgrades(et_rows.get(t, []), "EngineID", et["engine"])
        if tst is None:
            st["Level"] = 3
            notes.append(f"{t[12:]}: {engine_template} has none, stock level 3 (no upgrade)")
            continue
        st["Level"] = tst["Level"]
        for lv in sorted(tup):
            tr = tup[lv]
            r = new_row(t, st, lv, eid)
            common(r, tr)
            if "TorqueScale" in r:
                r["TorqueScale"] = tr["TorqueScale"]
            if t.endswith("Displacement"):
                r["Disp"] = int(round(st["Disp"] * tr["Disp"] / tst["Disp"]))
            if t.endswith("Flywheel"):
                r["MomentInertia"] = round(st["MomentInertia"] * STEP_FLYWHEEL[lv - st["Level"]], 8)
            add(t, r)
        notes.append(f"{t[12:]} stock {st['Level']} -> " + ", ".join(
            f"L{r['Level']} " + (f"x{r['TorqueScale']:.5f}" if "TorqueScale" in r else f"{r['MomentInertia']:.4f}")
            + (f" {r['Disp']} cc" if "Disp" in r else "") for r in added.get(t, [])))
    # camshaft: redline x the template's ratio (to 100 rpm), the torque curve x the template's upgraded / stock
    # curve at the same fraction of the redline
    t = "List_UpgradeEngineCamshaft"
    st = ours(t)
    tst, tup = stock_and_upgrades(et_rows.get(t, []), "EngineID", et["engine"])
    if st is not None and tst is not None:
        st["Level"] = tst["Level"]
        our_tc = curve_row(rows, st["TorqueCurveFullThrottleID"])
        t_st_tc = curve_row(et_rows, tst["TorqueCurveFullThrottleID"])
        for lv in sorted(tup):
            tr = tup[lv]
            t_up_tc = curve_row(et_rows, tr["TorqueCurveFullThrottleID"])
            r = new_row(t, st, lv, eid)
            common(r, tr)
            r["RedlineRPM"] = float(round(st["RedlineRPM"] * tr["RedlineRPM"] / tst["RedlineRPM"], -2))
            if r["RedlineRPM"] > st["TorqueCurveMaxRPM"]:
                raise UpgradeError(f"camshaft L{lv}: redline {r['RedlineRPM']} past the curve's {st['TorqueCurveMaxRPM']}")
            cid = _new_id(f, rows, "List_TorqueCurve", "TorqueCurveID", eid * 1000 + lv)
            tc = OrderedDict(our_tc)
            tc["TorqueCurveID"] = cid
            scale = tst["RedlineRPM"] / st["RedlineRPM"]
            n = int(st["NumRPMEntriesArray"])
            step = st["TorqueCurveMaxRPM"] / (n - 1)
            k_ts = t_up_tc["TorqueScale"] / t_st_tc["TorqueScale"]
            tc["TorqueScale"] = round(our_tc["TorqueScale"] * k_ts, 4)
            for i in range(n - 1):
                rpm_t = i * step * scale
                ratio = curve_at(t_up_tc, tr, rpm_t) / max(1e-9, curve_at(t_st_tc, tst, rpm_t))
                tc[f"v{i}"] = round(our_tc[f"v{i}"] * ratio / k_ts, 7)
            tc["ZeroThrottleTorqueScale"] = round(our_tc["ZeroThrottleTorqueScale"] * t_up_tc["ZeroThrottleTorqueScale"]
                                                  / t_st_tc["ZeroThrottleTorqueScale"], 4)
            r["TorqueCurveFullThrottleID"] = cid
            add(t, r)
            add("List_TorqueCurve", tc)
            peak = max(tc["TorqueScale"] * tc[f"v{i}"] for i in range(n - 1))
            notes.append(f"Camshaft stock {st['Level']} -> L{lv}: redline {st['RedlineRPM']:.0f} -> {r['RedlineRPM']:.0f} "
                         f"({engine_template} {tst['RedlineRPM']:.0f} -> {tr['RedlineRPM']:.0f}), curve x {engine_template}'s "
                         f"upgraded / stock at the same fraction of the redline (stored peak {peak:.1f} N m)")
    # turbo: the stock aspiration's table; levels above the stock one by FM4's formulas
    for t in TURBO_TABLES:
        st = ours(t)
        if st is None:
            continue
        tst, tup = stock_and_upgrades(et_rows.get(t, []), "EngineID", et["engine"])
        if tst is not None and not tup:
            # FM4 offers the template's stock turbo no upgrade at all (the Veyron 16.4 '09's W16: no turbo rows above
            # its stock level 1): neither does the port.  This stopped the build before, so no earlier car changes
            notes.append(f"{t[12:]} stock {st['Level']} (MaxScale {st['MaxScale']}): no upgrades, as {engine_template}'s")
            continue
        if tst is None or 3 not in tup:
            raise UpgradeError(f"{t}: {engine_template} has no stock and race rows to take the race boost from")
        s = st["MaxScale"]
        race = max(tup[3]["MaxScale"], s)
        if st["Level"] < 1:
            raise UpgradeError(f"{t}: a stock turbo at level {st['Level']} (FM4's stock turbos are level 1-3)")
        for lv in range(st["Level"] + 1, 4):
            m = race if lv == 3 else s + 0.6 * (race - s)
            r = new_row(t, st, lv, eid)
            common(r, tup.get(lv) or tup[3])
            r.update({"MaxScale": round(m, 6), "RobScale": round((3 * m + 1) / (4 * m), 6), "MinScale": round(1.025 - 0.1 * m, 6),
                      "MomentInertia": round(20 * m - 10, 4), "PowerMaxScale": round(160 * m - 110, 4)})
            add(t, r)
        notes.append(f"{t[12:]} stock {st['Level']} (MaxScale {s}) -> " + ", ".join(
            f"L{r['Level']} {r['MaxScale']}" for r in added.get(t, [])) + f" (race: {engine_template}'s {tup[3]['MaxScale']})")
    # positive-displacement supercharger: the same rule on M = ZeroRPMScale = RedlineRPMScale (all 29 stock DSC engines'
    # upgrades: RobScale (3M + 1) / 4M, level 2 = stock + 0.6 (race - stock); level 2 adds no mass, race 2-4 kg); race M,
    # prices and masses from supercharger_template (an FM4 car with a stock DSC), else the engine template
    t = "List_UpgradeEngineDSC"
    st = ours(t)
    if st is not None:
        sc_name = supercharger_template or engine_template
        sc_rows, sc = (et_rows, et) if sc_name == engine_template else template_rows(f, sc_name)
        tst, tup = stock_and_upgrades(sc_rows.get(t, []), "EngineID", sc["engine"])
        if tst is None or 3 not in tup:
            raise UpgradeError(f"{t}: {sc_name} has no stock and race supercharger rows to take the race boost from")
        s = st["ZeroRPMScale"]
        race = max(tup[3]["ZeroRPMScale"], s)
        for lv in range(st["Level"] + 1, 4):
            m = race if lv == 3 else s + 0.6 * (race - s)
            r = new_row(t, st, lv, eid)
            common(r, tup.get(lv) or tup[3])
            r.update({"ZeroRPMScale": round(m, 6), "RedlineRPMScale": round(m, 6), "RobScale": round((3 * m + 1) / (4 * m), 6)})
            add(t, r)
        notes.append(f"DSC stock {st['Level']} (M {s}) -> " + ", ".join(
            f"L{r['Level']} {r['ZeroRPMScale']}" for r in added.get(t, [])) + f" (race: {sc_name}'s {tup[3]['ZeroRPMScale']})")
    t = "List_UpgradeEngineIntercooler"
    st = ours(t)
    if st is not None:
        tst, tup = stock_and_upgrades(et_rows.get(t, []), "EngineID", et["engine"])
        for lv, (mss, mass) in sorted(INTERCOOLER.get(st["Level"], {}).items()):
            r = new_row(t, st, lv, eid)
            common(r, tup.get(lv) or tup.get(3))
            r["MaxScaleScale"], r["MassDiff"] = mss, mass
            add(t, r)
        notes.append(f"Intercooler stock {st['Level']} -> " + ", ".join(f"L{r['Level']} {r['MaxScaleScale']}" for r in added.get(t, [])))

    # ------------------------------------------------------------------ drivetrain
    did = ids["drivetrain"]
    t = "List_UpgradeDrivetrainClutch"
    st = ours(t)
    if st is not None:
        tst, tup = stock_and_upgrades(bt_rows.get(t, []), "DrivetrainID", bt["drivetrain"])
        for lv in range(st["Level"] + 1, 4):
            r = new_row(t, st, lv, did)
            common(r, tup.get(lv))
            k = STEP_CLUTCH[lv - st["Level"]]
            r["ClutchInTime"], r["ClutchOutTime"] = round(st["ClutchInTime"] * k, 6), round(st["ClutchOutTime"] * k, 6)
            add(t, r)
        notes.append(f"Clutch stock {st['Level']} ({st['ClutchInTime']} / {st['ClutchOutTime']} s) -> " + ", ".join(
            f"L{r['Level']} {r['ClutchInTime']} / {r['ClutchOutTime']}" for r in added.get(t, [])))
    t = "List_UpgradeDrivetrainTransmission"
    st = ours(t)
    if st is not None:
        # The stock gearbox keeps its level: the game's PI depends on it (the NSX's stock car computed 0.586442
        # with its 0.11 s gearbox called level 2 instead of 0.589010 at level 0, ratings identical; re-levelling
        # its engine parts and chassis changed nothing - bisect runs).  A level whose FM4 shift time
        # is slower than the stock gearbox's is left out (a street box under a DCT).
        lvl = st["Level"]
        tst, tup = stock_and_upgrades(bt_rows.get(t, []), "DrivetrainID", bt["drivetrain"])
        for lv in range(lvl + 1, 4):
            if SHIFT_TIME[lv] > st["GearShiftTime"] + 1e-9:
                notes.append(f"Transmission L{lv}: FM4's {SHIFT_TIME[lv]} s is slower than the stock {st['GearShiftTime']} s, left out")
                continue
            r = new_row(t, st, lv, did)
            common(r, tup.get(lv))
            r["GearShiftTime"] = SHIFT_TIME[lv]
            r["MomentInertia"] = round(st["MomentInertia"] * STEP_GEARBOX[lv - lvl], 6)
            if lv == 3:
                r.update(RACE_GEARBOX)
                if st.get("NumGears") == 10:
                    # a nine-speed stock gearbox's CVTShiftTime carries its ninth ratio (fm23car "nine_gears"); FM4's
                    # race six-speed gets a non-CVT gearbox's -1.0
                    r["CVTShiftTime"] = -1.0
            for col, v in ((transmission or {}).get(str(lv)) or {}).items():
                if col not in r:
                    raise UpgradeError(f"transmission L{lv}: no column {col}")
                r[col] = v
            add(t, r)
        notes.append(f"Transmission stock {lvl} (shift {st['GearShiftTime']} s) -> " + ", ".join(
            f"L{r['Level']} shift {r['GearShiftTime']}" + (" FM4's race 6-speed" if r["Level"] == 3 else "")
            for r in added.get(t, [])))
    for t, key, step in (("List_UpgradeDrivetrainDriveline", "DrivetrainId", STEP_DRIVELINE),):
        st = ours(t)
        if st is None:
            continue
        tst, tup = stock_and_upgrades(bt_rows.get(t, []), key, bt["drivetrain"])
        for lv in range(st["Level"] + 1, 4):
            r = new_row(t, st, lv, did)
            common(r, tup.get(lv))
            r["MomentInertia"] = round(st["MomentInertia"] * step[lv - st["Level"]], 6)
            add(t, r)
        notes.append(f"Driveline stock {st['Level']} -> " + ", ".join(f"L{r['Level']} {r['MomentInertia']}" for r in added.get(t, [])))
    t = "List_UpgradeDrivetrainDifferential"
    st = ours(t)
    if st is not None:
        tst, tup = stock_and_upgrades(bt_rows.get(t, []), "DrivetrainID", bt["drivetrain"])
        for lv in range(st["Level"] + 1, 4):
            tr = tup.get(lv)
            if tr is None:
                continue
            r = new_row(t, st, lv, did)
            common(r, tr)
            for c in r:
                if "LimitedSlip" in c:
                    r[c] = tr[c]
            add(t, r)
        notes.append(f"Differential stock {st['Level']} -> " + ", ".join(
            f"L{r['Level']} front {r['FrontLimitedSlipTorqueAccel']} rear {r['RearLimitedSlipTorqueAccel']} / "
            f"{r['RearLimitedSlipTorqueDecel']} centre {r['CenterLimitedSlipTorqueAccel']}" for r in added.get(t, []))
            + f" ({body_template}'s; split {st['RearToqueSplit']} kept)")

    # ------------------------------------------------------------------ platform
    cid, bid = ids["car"], ids["carbody"]
    t = "List_UpgradeBrakes"
    st = ours(t)
    if st is not None:
        lvl = next((k for k, v in BRAKE_FRICTION.items() if abs(v - st["GameFrictionScaleBraking"]) < 1e-6), st["Level"])
        st["Level"] = lvl
        tst, tup = stock_and_upgrades(bt_rows.get(t, []), "Ordinal", bt["car"])
        for lv in range(lvl + 1, 4):
            tr = tup.get(lv)
            if tr is None:
                continue
            r = new_row(t, st, lv, cid)
            common(r, tr)
            for c in ("FrontBrakeTypeID", "RearBrakeTypeID", "FrontCaliperPistons", "RearCaliperPistons",
                      "GameFrictionScaleBraking", "ReleasePointABSRearFullSteer"):
                r[c] = tr[c]
            for c in ("FrontBrakeSize", "RearBrakeSize"):
                r[c] = st[c] + (tr[c] - tst[c])
            add(t, r)
        notes.append(f"Brakes stock {lvl}" + (" (race already): none" if lvl == 3 else ""))
    # springs / dampers and anti-roll bars: the body template's upgrade / stock ratio on each Def value, FM4's
    # race ranges, ride heights by the same ratio of the stock height (race Max = the stock height)
    t = "List_UpgradeSpringDamper"
    st = ours(t)
    if st is not None:
        tst, tup = stock_and_upgrades(bt_rows.get(t, []), "Ordinal", bt["car"])
        st["Level"] = tst["Level"]
        for lv in sorted(tup):
            tr = tup[lv]
            r = new_row(t, st, lv, cid)
            common(r, tr)
            for side, base in (("Front", 0), ("Rear", 100)):
                pid = _new_id(f, rows, "List_SpringDamperPhysics", "SpringDamperPhysicsID", cid * 1000 + base + lv)
                mine = next(x for x in rows["List_SpringDamperPhysics"] if x["SpringDamperPhysicsID"] == st[f"{side}SpringDamperPhysicsID"])
                ts = next(x for x in bt_rows["List_SpringDamperPhysics"] if x["SpringDamperPhysicsID"] == tst[f"{side}SpringDamperPhysicsID"])
                tu = next(x for x in bt_rows["List_SpringDamperPhysics"] if x["SpringDamperPhysicsID"] == tr[f"{side}SpringDamperPhysicsID"])
                p = OrderedDict(mine)
                p["SpringDamperPhysicsID"] = pid
                for c in p:
                    if c == "SpringDamperPhysicsID" or tu[c] == ts[c]:
                        continue
                    fam = c[3:] if c[:3] in ("Def", "Min", "Max") else None
                    if fam in RACE_SPRINGS and c[:3] in ("Min", "Max") and tu["Min" + fam] != tu["Def" + fam]:
                        p[c] = RACE_SPRINGS[fam][0 if c.startswith("Min") else 1]
                    elif fam in RACE_SPRINGS or fam == "RideHeight":
                        p[c] = round(mine["Def" + fam] * tu[c] / ts["Def" + fam], 4)
                    elif isinstance(tu[c], float) and ts[c]:
                        p[c] = tu[c] if c in ("StaticCamber", "StaticToe", "Caster") else round(mine[c] * tu[c] / ts[c], 4)
                    else:
                        p[c] = tu[c]
                # the floor: FM4 lowers a car by its spring row's ride heights (street / sport fixed at Min = Def = Max,
                # race adjustable Min..Max, Max = stock on 521 of 522 race rows); each one under the floor is raised
                # to it, the rest of the range kept
                fl = (ride_floor or {}).get(side)
                if fl is not None:
                    was = tuple(p[k] for k in ("MinRideHeight", "DefRideHeight", "MaxRideHeight"))
                    for k in ("MinRideHeight", "DefRideHeight", "MaxRideHeight"):
                        p[k] = max(p[k], fl)
                    if was != tuple(p[k] for k in ("MinRideHeight", "DefRideHeight", "MaxRideHeight")):
                        notes.append(f"ride floor L{lv} {side.lower()}: min / def / max {was[0]} / {was[1]} / {was[2]} -> "
                                     f"{p['MinRideHeight']} / {p['DefRideHeight']} / {p['MaxRideHeight']}")
                add("List_SpringDamperPhysics", p)
                r[f"{side}SpringDamperPhysicsID"] = pid
            add(t, r)
        notes.append(f"Springs stock {st['Level']} -> " + ", ".join(f"L{r['Level']}" for r in added.get(t, []))
                     + f" ({body_template}'s rates / ride heights over its stock, on the port's; race ranges FM4's)")
    for t, base in (("List_UpgradeAntiSwayFront", 0), ("List_UpgradeAntiSwayRear", 100)):
        st = ours(t)
        if st is None:
            continue
        tst, tup = stock_and_upgrades(bt_rows.get(t, []), "Ordinal", bt["car"])
        st["Level"] = tst["Level"]
        mine = next(x for x in rows["List_AntiSwayPhysics"] if x["AntiSwayPhysicsID"] == st["AntiSwayPhysicsID"])
        ts = next(x for x in bt_rows["List_AntiSwayPhysics"] if x["AntiSwayPhysicsID"] == tst["AntiSwayPhysicsID"])
        for lv in sorted(tup):
            tr = tup[lv]
            tu = next(x for x in bt_rows["List_AntiSwayPhysics"] if x["AntiSwayPhysicsID"] == tr["AntiSwayPhysicsID"])
            r = new_row(t, st, lv, cid)
            common(r, tr)
            p = OrderedDict(mine)
            p["AntiSwayPhysicsID"] = _new_id(f, rows, "List_AntiSwayPhysics", "AntiSwayPhysicsID", cid * 1000 + base + lv)
            d = round(mine["DefSwaybarStiffness"] * tu["DefSwaybarStiffness"] / ts["DefSwaybarStiffness"], 4)
            p["DefSwaybarStiffness"] = d
            adjustable = tu["MinSwaybarStiffness"] != tu["DefSwaybarStiffness"]
            p["MinSwaybarStiffness"], p["MaxSwaybarStiffness"] = RACE_BAR if adjustable else (d, d)
            r["AntiSwayPhysicsID"] = p["AntiSwayPhysicsID"]
            add("List_AntiSwayPhysics", p)
            add(t, r)
        notes.append(f"{t[12:]} stock {st['Level']} ({mine['DefSwaybarStiffness']}) -> " + ", ".join(
            f"L{r['Level']}" for r in added.get(t, [])))
    t = "List_UpgradeCarBodyWeight"
    st = ours(t)
    if st is not None:
        tst, tup = stock_and_upgrades(bt_rows.get(t, []), "CarBodyId", bt["carbody"])
        st["Level"] = tst["Level"]
        for lv in sorted(tup):
            tr = tup[lv]
            r = new_row(t, st, lv, bid // 1000 if bid >= 1000000 else bid)
            common(r, tr)
            steps = lv - st["Level"]
            r["Mass"] = round(st["Mass"] * tr["Mass"] / tst["Mass"], 4)
            r["InitialMass"] = st["Mass"]
            r["CMHeight"] = round(st["CMHeight"] - 0.008 * steps, 4)
            toward = 1 if st["CMBackFront"] < 0.5 else -1
            r["CMBackFront"] = round(st["CMBackFront"] + toward * 0.0075 * steps, 4)
            if tr.get("PartsStringID") in (134, 135):
                r["PartsStringID"] = 134 if lhd else 135            # '-seatR' / '-seatL': the passenger seat
            add(t, r)
        notes.append(f"Weight stock {st['Level']} ({st['Mass']} kg) -> " + ", ".join(
            f"L{r['Level']} {r['Mass']} kg" for r in added.get(t, [])) + f" ({body_template}'s fractions)")
    t = "List_UpgradeCarBodyChassisStiffness"
    st = ours(t)
    if st is not None:
        # street / sport chassis below the race one: no geometry (PartsString 0; FM4's stock rows: level 1 offered on
        # 242 cars, level 2 on 366), as the body template's - its friction scales over its stock's times ours, its
        # mass as the same fraction of the car (a body template with stock 0 gives levels 1 and 2)
        tst, tup = stock_and_upgrades(bt_rows.get(t, []), "CarbodyId", bt["carbody"])
        tw, _ = stock_and_upgrades(bt_rows.get("List_UpgradeCarBodyWeight", []), "CarBodyId", bt["carbody"])
        mass = ours("List_UpgradeCarBodyWeight")["Mass"]
        for lv in sorted(l for l in tup if st["Level"] < l < 3 and not tup[l].get("PartsStringID")):
            tr = tup[lv]
            r = new_row(t, st, lv, bid // 1000 if bid >= 1000000 else bid)
            common(r, tr)
            for c in ("FrontLatFrictionScale", "RearLatFrictionScale", "FrontLongFrictionScale", "RearLongFrictionScale"):
                r[c] = round(st[c] * tr[c] / tst[c], 6)
            r["MassDiff"] = round(tr["MassDiff"] / tw["Mass"] * mass, 5)
            add(t, r)
        if added.get(t):
            notes.append(f"Chassis stock {st['Level']} -> " + ", ".join(
                f"L{r['Level']} +{r['MassDiff']} kg" for r in added[t]) + f" ({body_template}'s, no geometry)")
    if st is not None and race_chassis:
        mass = ours("List_UpgradeCarBodyWeight")["Mass"]
        if st["Level"] == 3:
            st["Level"] = 2                     # the values stay (4 FM4 cars: stock 2 at 0.995 / 0.9975)
        bar = [r for r in added.get("List_UpgradeAntiSwayFront", []) if r["Level"] == 3]
        r = new_row(t, st, 3, bid // 1000 if bid >= 1000000 else bid)
        r.update({"ManufacturerID": bar[0]["ManufacturerID"] if bar else 0, "Price": bar[0]["Price"] if bar else 2500,
                  "MassDiff": round(CHASSIS_RACE_MASS[st["Level"]] * mass, 5), "WeightDistDiff": 0.0,
                  "PartsStringID": 136, "CMHeightDiff": 1.0, "FrontLatFrictionScale": 1.0, "RearLatFrictionScale": 1.0,
                  "FrontLongFrictionScale": 1.0, "RearLongFrictionScale": 1.0})
        add(t, r)
        notes.append(f"Chassis stock {st['Level']} -> L3 race with the roll cage (cagerace), +{r['MassDiff']} kg")
    elif st is not None:
        notes.append(f"Chassis stock {st['Level']}: no race chassis (no roll cage)")
    t = "List_UpgradeTireCompound"
    st = ours(t)
    if st is not None:
        tst, tup = stock_and_upgrades(bt_rows.get(t, []), "Ordinal", bt["car"])
        for lv in sorted(l for l in tup if l > st["Level"]):
            r = new_row(t, st, lv, cid)
            common(r, tup[lv])
            r["TireCompoundID"] = tup[lv]["TireCompoundID"]
            add(t, r)
        notes.append(f"Tyre compound stock {st['TireCompoundID']} L{st['Level']} -> " + ", ".join(
            f"L{r['Level']} {r['TireCompoundID']}" for r in added.get(t, [])))
    for t, col, kcol in (("List_UpgradeCarBodyTireWidthFront", "FrontTireWidth", "CarBodyId"),
                         ("List_UpgradeCarBodyTireWidthRear", "RearTireWidth", "CarBodyId")):
        st = ours(t)
        if st is None:
            continue
        _, tup = stock_and_upgrades(bt_rows.get(t, []), kcol, bt["carbody"])
        n = tyre_steps if tyre_steps is not None else len(tup)
        for lv in range(1, n + 1):
            r = new_row(t, st, lv, bid // 1000 if bid >= 1000000 else bid)
            r[col] = st[col] + 10 * lv
            r["MassDiff"], r["Price"] = round(0.54 * lv, 2), 20 * (r[col] - 135)
            add(t, r)
        notes.append(f"{col} {st[col]} -> {st[col] + 10 * n} mm ({n} levels)")
    for t, col in (("List_UpgradeRimSizeFront", "FrontWheelDiameter"), ("List_UpgradeRimSizeRear", "RearWheelDiameter")):
        st = ours(t)
        if st is None:
            continue
        _, tup = stock_and_upgrades(bt_rows.get(t, []), "Ordinal", bt["car"])
        n = rim_steps if rim_steps is not None else len(tup)
        for lv in range(1, n + 1):
            r = new_row(t, st, lv, cid)
            r[col] = st[col] + lv
            r["MassDiff"], r["Price"] = round(1.36 * lv, 2), 200 * r[col] - 1600
            add(t, r)
        notes.append(f"{col} {st[col]} -> {st[col] + n} in ({n} levels)")
    if maker is not None:
        set_makers(added, maker)
        notes.append(f"part maker {maker} on every added row (0 on weight / transmission / tyre compound)")
    rep["upgrades (performance)"] = (f"engine from {engine_template} (stock levels and FM4's gains for its engine), "
                                     f"drivetrain / platform from {body_template}; " + "; ".join(notes))
    return added


# ---------------------------------------------------------------------------------------------- body kits

def parts_string(f, name):
    """List_PartsStrings id of a model part name (case-insensitive; 'SkirtLb,SkirtRb' for skirtLb)."""
    for i, s in f.execute("SELECT Id, PartsString FROM List_PartsStrings"):
        if s.split(",")[0].lower() == name.lower():
            return i
    raise UpgradeError(f"part {name} is not in List_PartsStrings (FM4 shows only those as kit parts)")


def _aero_row(stock, aid, df0, df1, drag0, drag1):
    a = OrderedDict(stock)
    a.update({"AeroPhysicsID": aid, "Drag0": drag0, "Downforce0": round(df0, 4), "Drag1": drag1, "Downforce1": round(df1, 4)})
    return a


def kit_maker(level, parts_string_id, own):
    """FM4's maker for a kit row: Forza on race kits and race hoods, else the car's own part maker (module doc)."""
    if level == 3 or int(parts_string_id) in RACE_HOODS or own is None:
        return FORZA_MAKER
    return own


def kit_rows(f, rows, ids, kits, rep, mass, maker=None):
    """Body-kit rows for the kit parts the model carries.  kits: [{"slot": front_bumper / rear_bumper / side_skirt /
    rear_wing, "part": FM4 part name (bumperFrace, bumperFb, skirtLb, wingb ...), "level": 1-3, "maker": optional}]
    in shop order.  Aero by FM4's per-level rules from the stock aero row (module doc).  maker: the car's own
    part maker, for street / sport kits (race kits are Forza's); a slot entry's "maker" overrides."""
    added = OrderedDict()
    notes = []
    cid, bid = ids["car"], ids["carbody"]

    def add(t, r):
        rows.setdefault(t, []).append(r)
        added.setdefault(t, []).append(r)
    seq = {}
    for k in kits:
        slot = SLOTS.get(k["slot"])
        if slot is None:
            raise UpgradeError(f"kit slot {k['slot']}")
        t = slot[0]
        st = [r for r in rows.get(t, []) if r["IsStock"] == 1]
        if len(st) != 1:
            raise UpgradeError(f"{t}: no single stock row")
        st = st[0]
        lv = k["level"]
        seq[t] = seq.get(t, 0) + 1
        r = OrderedDict(st)
        keyv = bid if "CarBodyID" in r else cid
        r["Id"] = _new_id(f, rows, t, "Id", keyv + seq[t] if keyv >= 1000000 else keyv * 1000 + seq[t])
        r["Level"], r["IsStock"], r["Sequence"] = lv, 0, seq[t]
        r["PartsStringId"] = str(parts_string(f, k["part"].split(",")[0]))
        r["ManufacturerId"] = k.get("maker", kit_maker(lv, r["PartsStringId"], maker))
        if k["slot"] == "front_bumper" or k["slot"] == "rear_wing":
            table = FRONT_KIT if k["slot"] == "front_bumper" else WING_KIT
            m, drag, wind, price, shared = table[lv]
            r.update({"MassDiff": m, "DragScale": drag, "WindInstabilityScale": wind, "Price": price})
            sa = next(a for a in rows["List_AeroPhysics"] if a["AeroPhysicsID"] == st["AeroPhysicsID"]) \
                if any(a["AeroPhysicsID"] == st["AeroPhysicsID"] for a in rows.get("List_AeroPhysics", [])) else None
            if sa is None or st["AeroPhysicsID"] < 100:
                # a shared stock row (FM4's zero rows 1 / 5): FM4's own shared kit rows (front 2 / 3 / 4, wing
                # 6 / 7 / 8), already in its database
                r["AeroPhysicsID"] = shared
                aero = f"FM4's shared aero {shared}"
            else:
                s = sa["Downforce0"]
                base = cid * 1000 + (400 if k["slot"] == "front_bumper" else 900)
                aid = _new_id(f, rows, "List_AeroPhysics", "AeroPhysicsID", base + seq[t])
                fixed = k.get("aero")
                if fixed:
                    # a kit that takes aero away (a wing removed: registry slot "aero" {"downforce_scale", "mass_diff"}):
                    # one fixed downforce, the stock's x the scale, not adjustable, the stock drag; FM4's level formulas
                    # below all add downforce
                    ds = float(fixed["downforce_scale"])
                    a = _aero_row(sa, aid, s * ds, s * ds, sa["Drag0"], sa["Drag1"])
                    if "mass_diff" in fixed:
                        r["MassDiff"] = float(fixed["mass_diff"])
                elif lv == 1:
                    a = _aero_row(sa, aid, s, s, sa["Drag0"], sa["Drag1"])
                elif lv == 2:
                    add_lb = 20 if k["slot"] == "front_bumper" else 50
                    drag = 5.0 if k["slot"] == "front_bumper" else 10.0
                    a = _aero_row(sa, aid, s + add_lb * LB, s + add_lb * LB, drag, drag)
                else:
                    if k["slot"] == "front_bumper":
                        a = _aero_row(sa, aid, 0.75 * s + 50 * LB, 1.25 * s + 100 * LB, 10.0, 20.0)
                    else:
                        a = _aero_row(sa, aid, 0.75 * s + 75 * LB, 1.25 * s + 200 * LB, 20.0, 45.0)
                # registry slot "aero_row" {column: value}: the kit's own aero (a wing FM4 or its sibling cars have figures
                # for), over the level's formulas
                for c, v in (k.get("aero_row") or {}).items():
                    if c not in a:
                        raise UpgradeError(f"{k['part']}: aero_row column {c}")
                    a[c] = v
                add("List_AeroPhysics", a)
                r["AeroPhysicsID"] = aid
                aero = f"aero {a['Downforce0']}-{a['Downforce1']} kg, drag {a['Drag0']}-{a['Drag1']} (stock {s})"
        elif k["slot"] == "rear_bumper":
            m, drag, wind, price, (dff, dfr) = REAR_KIT[lv]
            r.update({"MassDiff": m, "DragScale": drag, "WindInstabilityScale": wind, "Price": price,
                      "BodyAeroForwardDownforceFront": dff, "BodyAeroForwardDownforceRear": dfr})
            aero = f"body downforce +{dff} / +{dfr}"
        elif k["slot"] == "side_skirt":
            if lv != 1:
                raise UpgradeError("FM4's side skirts are level 1 only")
            r.update({"MassDiff": round(0.002 * mass, 4), "DragScale": 0.99, "WindInstabilityScale": 0.99, "Price": 500})
            aero = "no aero"
        else:
            raise UpgradeError(f"kit slot {k['slot']} has no rows")
        for c, v in (k.get("row") or {}).items():       # registry slot "row" {column: value} (price, mass ...)
            if c not in r:
                raise UpgradeError(f"{k['part']}: row column {c}")
            r[c] = v
        add(t, r)
        notes.append(f"{k['part']} ({t[12:]} L{lv}, PartsString {r['PartsStringId']}, maker {r['ManufacturerId']}): "
                     f"+{r['MassDiff']} kg, drag x{r['DragScale']}, {aero}")
    rep["upgrades (body kits)"] = "; ".join(notes)
    return added
