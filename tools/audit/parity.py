"""Summarize a complete simdiff run and optional sweep logs and frame counts without running the game."""
import argparse
import ast
import csv
from collections import Counter, defaultdict
from pathlib import Path
import re

AREAS = {
    "AI": """
        dos_sighting_range dos_recon_leader_range dos_ai_fire_deadline
        ai_volley_without_target dos_ai_fire_arc ai_weapon_pick
        ai_nav_turn dos_obstacle_probe manoeuvre_closing
        manoeuvre_step manoeuvre_approach dos_flank_waypoints
        manoeuvre_flank dos_empty_weapons_manoeuvre manoeuvre_circle
        manoeuvre_circle_replay manoeuvre_glide ai_descent_jets
        manoeuvre_jump_climb manoeuvre_start manoeuvre_choose
        missile_warning patrol_sweep flank_pick
        dos_ai_fire_decision dos_ai_start_decision dos_ai_contact_rules
        """.split(),
    "Weapons and damage": """
        heat_state heat_sink_tiers heat_override_roll
        shutdown_cookoff weapon_parameters reticle_nearest_contact
        missile_lock_range dos_lock_centres dos_lock_window
        projectile_pool projectile_contact_math projectile_obstruction
        projectile_convergence projectile_launch projectile_guidance
        projectile_frame dos_detached_part_uses_current_pose dos_debris_random_and_motion
        dos_breach_sequence dos_damage_random_order player_scenery_shots
        dos_volley_warning_order dos_splash_lifetime dos_blast_damage
        dos_pulse_repeat dos_empty_weapon_release dos_volley_handoff
        dos_weapon_selection_effects dos_scenery_rebound_unit_damage collision_damage
        dos_scenery_collision_damage dos_collision_location_edges dos_collision_bearing
        """.split(),
    "Movement and collision": """
        jump_jet_fuel leg_turn_demand dos_collision_lods
        dos_hull_bounds dos_scenery_pose dos_scenery_contact dos_mixed_sphere_move
        terrain_child_bounds dos_mixed_contact dos_terrain_sibling_normals
        dos_sphere_ray servo_step dos_leg_heading
        dos_contact_controller_state dos_simultaneous_unit_contacts dos_scenery_collision_lods
        dos_motion_plane dos_motion_lift dos_unit_bounce
        dos_unit_rebound_contact dos_face_normal dos_face_response
        dos_drive_servo servo_setup turret_twist
        seg_poly
        """.split(),
    "Objectives and orders": """
        dos_objective_nav_reach dos_nav_approach_range dos_protection_losses
        dos_star_deadline dos_star_order dos_forced_objective
        dos_star_orders_after_result
        """.split(),
    "Rendering and pose": """
        dos_viewport_spans damage_shade dos_animation_frames
        dos_skeletal_pose dos_camera_ground dos_polygon_facing
        dos_wire_faces dos_effect_outline_pose dos_target_face_clip
        """.split(),
    "Sound events": """
        dos_positional_sound_draws dos_startup_sound_order dos_volley_sound_order
        """.split(),
    "Control inputs": """
        dos_drive_input_order torso_inputs
        """.split(),
    "Shared math and RNG": """
        dos_random_stream dos_shared_rotations dos_inverse_sine dos_cosine_wrap
        """.split(),
}


def require(condition, message):
    if not condition:
        raise ValueError(message)


def audit(path):
    registered = {f.name for f in ast.parse(Path(__file__).with_name("simdiff.py").read_text()).body
                  if isinstance(f, ast.FunctionDef) and any(isinstance(d, ast.Name) and d.id == "test"
                                                            for d in f.decorator_list)}
    require(Counter(n for names in AREAS.values() for n in names) == Counter(registered),
            "Update AREAS to include every registered group exactly once")
    rows = {}
    for line in path.read_text().splitlines():
        match = re.fullmatch(r"(\w+)\s+PASS\s+(\d+) checks, 0 differ", line.strip())
        if match:
            name, count = match.groups()
            require(name not in rows and int(count), line)
            rows[name] = int(count)
        else:
            require(not re.search(r"\b(PASS|FAIL|ERROR|Traceback)\b", line), line)
    require(rows.keys() == registered, f"Missing or unexpected groups: {registered ^ rows.keys()}")
    for area, names in AREAS.items():
        print(f"{area:24} {len(names):3} passed  {sum(rows[n] for n in names):9,} checks")
    print(f"Total {len(rows)} groups, {sum(rows.values()):,} checks")


def scene_groups():
    shell = Path(__file__).resolve().parents[1].joinpath("mw2shell.c").read_text()

    def table(name):
        source = shell.split(name + "[", 1)[1].split(";", 1)[0]
        return [s.upper() for s in re.findall(r'"(\w{4}SCN1)"', source, re.I)]

    campaign = table("CAMPAIGN_SCEN")
    groups = {
        "Wolf": campaign[:16],
        "Jade Falcon": campaign[16:],
        "Training": [f"TN{clan}{n}SCN1" for clan in "JW" for n in range(1, 7)],
        "Instant Action": table("IA_SCEN"),
        "Variants": [s + "SCN1" for s in "BRO2 CIN2 FUC2 MAR2 RUS2".split()],
    }
    all_scenes = [s for group in groups.values() for s in group]
    require(len(campaign) == 32 and len(all_scenes) == len(set(all_scenes)) == 59, "Check shell scene tables")
    groups["All"] = all_scenes
    return groups


def frames(path):
    groups = scene_groups()
    values = {}
    stable = matched = repeated = identical = 0
    with path.open(newline="") as stream:
        for row in csv.DictReader(stream):
            scene = row.pop("scene")
            require(scene not in values, f"Repeated frame row for {scene}")
            require(all(v == "" or 0 <= int(v) <= 64000 for v in row.values()), scene)
            # Choose the first nonblank sample, even if its match count is zero.
            value = row["matching_1"] or row["matching_2"]
            require(value != "", f"No usable reference for {scene}")
            values[scene] = int(value)
            paired = bool(row["matching_1"] and row["matching_2"])
            require(bool(row["dos_repeat"]) == paired, scene)
            repeated += paired
            identical += row["dos_repeat"] == "64000"
            require(bool(row["stable"]) == bool(row["stable_matching"]), scene)
            if row["stable"]:
                require(paired and int(row["stable_matching"]) <= min(int(row["stable"]), values[scene]), scene)
                stable += int(row["stable"])
                matched += int(row["stable_matching"])
    require(set(values) == set(groups["All"]), "Check frame scene list")
    for name, scenes in groups.items():
        exact = sum(values[s] == 64000 for s in scenes)
        count = sum(values[s] for s in scenes)
        print(f"{name:16} {count / (64000 * len(scenes)):.4%} RGB agreement, {exact}/{len(scenes)} exact frames")
    print(f"{identical}/{repeated} identical DOS repeats, {matched}/{stable} stable pixels agree")


def sweep(directory):
    groups = scene_groups()
    scenes = set(groups["All"])
    runs = Counter()
    pairs, nodes = defaultdict(set), defaultdict(set)
    for mech in "FRM KTF JNR NVA STM MDG HLB RFL SMN TBR GRG WHM MRD WHK DRW ELE TAR BTM".split():
        path = directory / (mech + "00STD.log")
        seen, failures = set(), []
        log = path.read_text()
        require(f"({path.stem}," in log.splitlines()[0], f"{path}: wrong requested loadout")
        for block in re.split("^=== ", log, flags=re.M)[1:]:
            scene = block.split()[0]
            require(scene in scenes - seen, f"{path}: unexpected {scene}")
            seen.add(scene)
            count, player = re.search(r"(\d+) nodes in table 0, .* player (\w+)", block).groups()
            states = re.findall(r"^  node\s+(\d+)\s+\S+\s+\S+\s+\S+\s+(ok|ACTIVE|waiting|FAILED)\b", block, re.M)
            require(len(states) == len(set(i for i, _ in states)) == int(count), scene)
            for index, state in states:
                nodes[scene, index].add(state)
            result, = re.findall(r"^RESULT " + scene + r"\s+(.+?)\s+[\d.]+ s.*fallbacks 0\s*$", block, re.M)
            runs[result] += 1
            pairs[scene, player].add(result)
            if result != "Mission successful":
                failures.append(scene)
        require(seen == scenes, f"{path}: missing {scenes - seen}")
        print(mech, len(seen) - len(failures), "successful. Exceptions", *failures)
    print(sum(runs.values()), "runs", runs)
    print(len(pairs), "distinct pairs", Counter(tuple(sorted(v)) for v in pairs.values()))
    terminal = {"ok", "FAILED"}
    for name, group in groups.items():
        outcomes = [v for (scene, _), v in pairs.items() if scene in group]
        states = [v for (scene, _), v in nodes.items() if scene in group]
        wins = sum(v == {"Mission successful"} for v in outcomes)
        resolved = sum(bool(terminal & v) for v in states)
        print(f"{name:16} {wins}/{len(outcomes)} pairs won, {resolved}/{len(states)} nodes reached a result")
    both = sum(terminal <= v for v in nodes.values())
    print(f"{both} table 0 nodes reached both outcomes")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", type=Path)
    parser.add_argument("--sweeps", type=Path)
    parser.add_argument("--frames", type=Path)
    args = parser.parse_args()
    audit(args.log)
    if args.sweeps:
        sweep(args.sweeps)
    if args.frames:
        frames(args.frames)
