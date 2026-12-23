"""Makes height, roughness and metal maps from textures extracted by extract.cpp.

Usage: make_maps.py <extracted folder> <output folder>     (make_maps.py --test: self-check)

- Height: the normal map integrated, so it holds the same relief as the game's own bumps. In texels.
  Most level textures have normal maps that are inside out (gaps between planks stand proud); they
  are found by comparing with the painted colour, turned over, and marked in the .gmat so that the
  renderer can turn their normals over too.
- Roughness: the material's specular exponent, varied per texel by its specular map.
- Metal: not in the game's data. METAL below lists the metal textures, judged by eye.

Writes <key>.gmat for the renderer (key: see extract.cpp), all archives into one folder, and PNGs to
look at with a report into previews/<extracted folder's name>.
"""
import collections
import os
import struct
import sys

import numpy as np
from PIL import Image, ImageFilter

from glow import GLOW, glow_map

# Not stored in most materials. 1 is what the shader constants held for most draws of a captured
# frame, and the disc files store 5, 10 and 20 but hardly ever 1.
DEFAULT_EXPONENT = 1.0
# Painted metal whose files say nothing about its shine, neither an exponent nor a specular map, by eye.
EXPONENT = {'barreljunk': 10, 'junkbarrel': 10, 'ship_fairyrm_lamps_01': 10, 'troll_box_gears': 10}

# File name of the diffuse texture -> which texels are metal: all, the grey ones, the golden ones, or painted armour:
# all but what is pale, as bone and cloth, or the dark ones: bombs, not their fuses and signs.
METAL = {
    'cannonball': 'all', 'metaltex_smooth': 'all', 'metaltex_copper': 'all', 'darkmetal': 'all',
    'silver_rivets': 'all', 'bucket': 'all', 'treasure_coin_a': 'all',
    'treasure_coinhole_a': 'all', 'treasure_coinhole_b': 'all', 'treasure_smallcoin_silver': 'all',
    'elves_coin_copper': 'all', 'treasure_pandoran_ring': 'all', 'cynder_medallion': 'all',
    'arkeyan_robot2b': 'all', 'arkeyan_robot_hand01': 'all',
    # Held by the villagers: wood with bands of iron. And loot: bags of coins, a goblet, jewels in silver.
    'mabu_wash_bucket': 'iron', 'treasure_pirate_moneybag': 'grey', 'treasure_ring': 'grey',
    'pirate_coin_copper': 'grey', 'pirate_coin_gold': 'grey', 'pirate_coin_silver': 'grey',
    'treasure_cynder_coin_skull_copper': 'grey', 'treasure_cynder_coin_skull_gold': 'grey',
    'treasure_cynder_coin_skull_silver': 'all', 'treasure_pirate_goblet': 'all', 'treasure_gearcoin': 'all',
    'treasure_hook_new': 'all', 'treasure_medallion_new': 'all', 'treasure_owl_lamp': 'all', 'treasure_parrot1_chest': 'all',
    'treasure_elves_green_jade_crown': 'all', 'treasure_elves_leaf_cluster_c': 'all', 'treasure_elves_necklace_new_c': 'all',
    'barrel_top': 'grey', 'crank': 'grey', 'turntable_switch_01': 'grey',
    'treasurechestv2': 'gold',
    # Flynn's ship: painted and worn plates, rails and pipes.
    'ship_deck_01': 'all', 'ship_hulltile_01': 'all', 'ship_door_01': 'all', 'ship_hatch_01': 'all',
    'ship_metaltubetile_01': 'all', 'ship_pilothouseext_01': 'all', 'ship_pipes_01': 'all',
    'ship_propblade_01': 'all', 'ship_propcowl_01': 'all', 'ship_railing_01': 'all',
    'ship_railinginterior_01': 'all', 'ship_railmain_01': 'all', 'ship_spotlight_01': 'all',
    'ship_towerext_01': 'all', 'ship_towerint_floor_02': 'all', 'ship_trim_01': 'all',
    'ship_turnbuckle_01': 'all', 'ship_ventdetail_01': 'all', 'ship_cannondeck_cannonswitch_01': 'all',
    'iron': 'all', 'rusty_pipe2': 'all', 'pipes2': 'all', 'metal_gold': 'all',
    'metaldistressed_08': 'all', 'metal_bridge64_01': 'grey', 'metaltex_rough': 'all',
    'titanchain_metal': 'all', 'titanrig_metal_new': 'all', 'turret_metal': 'all',
    'airship_parts_engine_01': 'all',
}
# Seen on contact sheets of all archives.
for _kind, _names in {
    'all': '''
        202_arrow_wall_arrow 202_arrow_wall_cap 203_drill_block_crusher anchor anvil_c ark_rivet arkeyan_bomb_hatch
        arkeyan_destructible_01 arkeyan_door_trigger arkeyan_hatch arkeyan_hatch_grate arkeyan_robot arkeyan_robot_hand02
        arkeyan_robot_rusty3 arkeyan_security_key arkeyan_security_panel arkeyan_shield_base arkeyan_spear
        arkeyanfencer_diffuse arkeyanheavy_diffuse arkeyanheavyshield_diffuse arkeyanlobber_diffuse arkeyannear_diffuse
        arkeyannearsimple_diffuse arkeyan_sniper_diffuse arkeyan_sniper_weapon_diffuse barrel_arkeyan_large barrel_arkeyan_small
        barrel_indestructible barrel_oil barrel_troll_intact big_bullet biggear_01 blade blade_floor bolt_01 bolt_top
        bossdrill_arm_diffuse bossdrill_back_diffuse bossdrill_tanktread_diffuse bossdrill_torso_diffuse box_metal brass brass_rivet
        bucket02 button_action_arkeyan button_rotation_arkeyan cannon cannon_artillery_01 cannon_artillery_shell cannon_base2
        cannon_cap cannon_gear cannonball_big canon_texture chompybot_steam_diffuse clam_shucking_robot_dif
        clam_shucking_robot_handle_dif copper_greenish copperbolt cyclops_barrel_parts cyclopsgiant_armorl2_diffuse
        cyclopsgiant_armorl3_diffuse cyclopsgiant_armorl4_diffuse cynder_ring_gold darkmetal01 diamondplate distressedmetal_05
        door_arkeyan_heavy door_arkeyan_small_descending_dm door_large_dm door_metal doorgate_new doorsteel drill drillbot_diffuse
        drillbotcolor_new drillbotweapon02 drillbotweapon03 fan_blades2_sm_lgnd fan_blades_new2 fan_blades_sm fan_blades_sm2
        fan_blades_sm_lgnd flameknight_armor1 flameknight_armor1_lgnd gatespike_arkeyan gatlin_new gear gear2 gear5 gear_a gear_b
        gear_bg gear_c gear_d gear_side gearbutton gearcenter gearcorner geartooth ghost_machinegear ghosteaterchain_v2
        ghostship_grate ghostship_metal_fixtures ghostship_metal_fixtures_b giantrobot_diffuse2 gold gold_railing goldencheat_coinbig
        goldencheat_guns_c goldenpot goldensafe grate_metal iron_gate_02_keyless iron_post jg_anvil kaosrobot_diffuse kaosrobot_face_diffuse
        landshark_brass_knuckles lantern_ship legendary_golden_floss_gold lock02 lock_gold lock_slim_new lockcasing2 metal_base
        metal_fixtures_tech metal_floor metal_floor_01 metal_gear_rotate metal_gears_tech metal_overlay metal_pan2 metal_pan4
        metal_pan5 metal_post metal_post_02 metal_redb metal_sheeting_tech metal_silver metal_wallc metal_walls_tech
        metal_with_holes metalbracer metalfirepit metaltex_copper_c metaltex_smooth_c metaly pandoran_turret_dif
        pandoranguardshieldupgradenew1 pandoranguardshieldupgradenew2 pandoranguardshieldupgradenew pendulum_hand_weight
        pgswordupgrades_new pipe_band_02 pipe_band_c pipe_band_new pipes_03 pipes_color pipesa pirate_cannonnew pirate_metal
        pirate_metal_rail pirate_orange_rail platformwall_iron_01 podmetal rail railing railing_01 ride_wall_metal ring_gold rivet
        rivet_collar rivet_tny robotgiant2_diffuse robotgiant2_diffuse_lgnd robotgiant2_fingercannon_l2
        robotgiant2_fingercannon_l2_lgnd robotgiant2_mine robotgiant2_mine_lgnd robotgiant2_rocketfist_l1
        robotgiant2_rocketfist_l1_lgnd rockdragonarmor rotating_arm_arkeyan rotating_gear rough_metal_01 seadogcaptaincannon
        seamed_pipe_01 seamed_pipe_02 shield shieldblocker_diffuse shieldknight3color shieldknightcolor shieldknightcolor_grey
        ship_anchor_01 ship_bilgepump_01 ship_boltdetail_01 ship_bracket_01 ship_caliroom_cabhandlehinge_01
        ship_caliroom_woodstove_01 ship_cannon_01 ship_deck_01_paintb ship_dragon_enginetile_01 ship_dragon_head_01
        ship_dragon_scales_01 ship_dragon_scales_02 ship_dragon_tail_01 ship_dragon_top_01 ship_dragon_wingribs_01
        ship_fincoupling_01 ship_flynnroom_desktop_01 ship_flynnroom_hologrambase_01
        ship_flynnroom_hologramprojector_01 ship_gally_stove_01 ship_gameroom_barpole_01 ship_instruments_01 ship_interiorwalls_01
        ship_interiorwalls_02 ship_lightfixture_01 ship_pilothouseext_rust ship_pilothouseext_tile ship_pipes_02 ship_pipevalve_01
        ship_pipevalvehandle_01 ship_porthole_01 ship_propeller_bow_01 ship_propeller_masthead ship_propeller_tailprop_01
        ship_propeller_tailpropblade_01 ship_railmainback_01 ship_rivet_01 ship_rustypipe_01 ship_stormwindow_01
        ship_towerint_cntrlpnlbase_01 ship_towerint_floor_01 ship_towerint_floorcntr_01 ship_ventdetailred_01 stainless_metal
        start_area_metal_post steampunk_turretl1_diffuse steampunk_turretl2_diffuse steel_support
        suitofarmor_diffuse tank_02 tech_slicer_blade toy_anvil_portal_01 toy_cannon toy_shield_01 treasure_coinhole_c
        treasure_smallcoin troll_bolt_new troll_coin_gold troll_coin_silver_new troll_pipe_stack01 trophy_silver_new
        vfx_turret_ball_outer water_area_metal waterdragon2_tank_diffuse whale_chain
        ao_spearheadupgrade1_diffuse dinorangarmorupgrade_new eagleweapon_diffuse eagleweapon_diffuse_lgnd
        eagleweapon_l2_diffuse eagleweapon_l2_diffuse_lgnd eagleweapon_l3_diffuse eagleweapon_l3_diffuse_lgnd elfheavyshield_b
        elfnear_armor elves_coin_copper_c flameknightweapons flameknightweapons_lgnd giantfire_armor_diffuse
        giantmagic_swordl1_diffuse_alt giantmagic_swordl2_diffuse giantmagic_swordl3_diffuse grillgruntcolor_weapona1_diffuse
        grillgruntweapon_v3 icevalkyrie_helmetl2 icevalkyrie_helmetl2_lgnd spyrojr_armor_diffuse steampunkattachment_diffuse
        steampunkwrench_diffuse teethhelmet_color
        steampunkwrench_l2_diffuse undeadriderweaphon_diffuse undeadriderweaphonl1_diffuse whale_weapon_diffuse golden_cheat_coin''',
    'dark': 'bomb bomb_red bomb_ball',
    'armor': '''
        pandoranguard pandoranguard_diffuse pandoranguardlegendary flameknightcolor_lgnd flameknightcolor_new
        cyclopsnear2_armor ship_propeller_wingprop_01 ship_fin_01''',
    'grey': '''
        barrel barrel_top_blue barrel_top_green barrel_top_yellow barrel_explo dynamitebarrel_diffuse metal_bridge_01 hammer
        hat_minion_kight_helm clock_ship chest_gear
        ship_crane_01 ship_wheel_01 rigging_block titanlife_armorl3_diffuse''',
    'gold': 'crown_c rotating_platform_gear shipwheel barreltop airship_music_player',
}.items():
    METAL.update(dict.fromkeys(_names.split(), _kind))
# Those with metal in some places only: boxes (left, top, right, bottom, as shares of the texture) and what in them is
# metal: all, the golden parts, or those and the blue ones.
METAL.update({
    # Sprocket: the straps of her cuffs, belt and boots, the riveted boots and the badge; her dress has seams, it is cloth.
    'steampunk_diffuse': [((.01, 0, .33, .065), 'gold'), ((.02, .2, .65, .325), 'gold'), ((.515, .425, .69, .765), 'blue'),
                          ((.69, .615, .745, .685), 'blue'), ((.54, .765, .88, .985), 'blue'), ((.885, .48, 1, .6), 'blue')],
    # Fright Rider: the plates of his armour, not his skin, the leather and the plume.
    'undeadriderbody_diffuse': [((0, 0, .365, .215), 'all'), ((.365, .14, .4, .215), 'all'), ((0, .215, .505, .37), 'all'),
                                ((0, .29, .175, .5), 'all'), ((0, .49, .46, .705), 'all'), ((.46, .49, .52, .68), 'all'),
                                ((.52, .44, .795, .69), 'all'), ((0, .7, .325, .775), 'all'), ((.89, .72, 1, .825), 'all')],
    # Flameslinger: his golden scales, plate and buckle, not the leather straps.
    'firearcher_diffuse': [((.5, .4, .79, .65), 'gold'), ((.545, .815, .7, .93), 'gold'), ((.67, .55, 1, .905), 'gold'),
                           ((.7, .32, 1, .62), 'gold')],
    # Drobot: his blue and golden plates, not the scaly skin, the claws and the teeth.
    'metaldragon_diffuse': [(box, 'all') for box in (
        (0, .28, .185, .7), (.185, .36, .225, .6), (.215, .32, .345, .52), (.345, .39, .46, .52), (.455, .405, .6, .55),
        (.59, .46, .745, .615), (.69, .235, .84, .385), (.13, .27, .315, .32), (.3, .5, .53, .87), (.22, .5, .3, .6),
        (.21, .79, .3, .86), (.01, .69, .175, .855), (.535, .555, .665, .89), (.59, .89, .665, .99), (.655, .44, .86, .88),
        (.79, .255, 1, .865), (.64, .865, 1, 1))],
    'metaldragoncolor': [(box, 'all') for box in (
        (0, 0, .5, .47), (.05, .47, .33, .58), (.06, .58, .11, .63), (.5, 0, .77, .29), (.77, 0, 1, .42),
        (0, .665, .36, .785), (.1, .785, .36, 1), (.38, .94, .52, 1), (.52, .85, .84, 1), (.835, .59, 1, 1))],
    # Bouncer: his finger guns, not the rubber of his wheel.
    'robogiant2_att_weel_diffuse': [((.05, 0, .65, .42), 'all')],
    # Dino-Rang: the golden edges and plates of his armour, not the leather and the scales.
    'dinorang_diffuse': [(box, 'gold') for box in (
        (0, 0, .48, .05), (.46, 0, .86, .2), (.05, .19, .4, .235), (.37, .15, .5, .27), (.12, .22, .31, .31),
        (.12, .385, .23, .53), (.08, .5, .26, .62))],
    # Gill Grunt: the brass of his harpoon gun, its gauge and the buckles.
    'gillgrunt_diffuse': [((.19, 0, .215, .23), 'all'), ((.25, .06, .42, .1), 'all'), ((.28, .16, .4, .25), 'gold'),
                          ((.41, .15, .53, .27), 'all'), ((.54, .12, .65, .17), 'gold'), ((.52, .17, .64, .25), 'all'),
                          ((.56, .36, .63, .42), 'grey'), ((.8, .63, .87, .69), 'grey'), ((.11, .36, .17, .42), 'grey')],
    'grillgruntweapon_v2': [((.68, .2, 1, .9), 'all')],
    # Wham-Shell: the golden edges of his shell.
    'crustbuckler_diffuse': [((.17, .07, .43, .29), 'gold'), ((0, .48, .29, 1), 'gold'), ((.72, .34, .86, .62), 'gold')],
    # Lightning Rod: his belt.
    'stormgiant_diffuse': [((.4, 0, .98, .12), 'gold')],
    # Stealth Elf: her blades.
    'stealthelf_diffuse': [((.06, 0, .44, .11), 'all')],
    'knifeupgrades': [((.37, .43, 1, 1), 'all')],
    # Flameslinger: the fittings of his bow.
    'firearcherweapon_01_diffuse': [((0, 0, 1, .3), 'all')],
    'firearcherweapon_01': [((0, 0, 1, .3), 'all')],
    # Eye Brawl: the silver of his shoulders and the golden edges.
    'cyclopsgiant_diffuse': [((.13, .58, .35, 1), 'all'), ((.65, .58, .88, 1), 'all')] + [(box, 'gold') for box in (
        (0, .08, .3, .36), (.7, .08, 1, .36), (.25, .2, .41, .36), (.32, .26, .68, .42), (.59, .2, .75, .36), (.02, .47, .16, .53),
        (.85, .47, .98, .53), (.26, .46, .4, .67), (.61, .46, .75, .67), (.29, .7, .43, .87), (.6, .7, .71, .87), (.25, .88, .75, 1))],
    # Jet-Vac, Chill, Shroomboom, Voodood, Pop Fizz: what they carry.
    'eaglebackpack_l2_diffuse': [((.38, 0, 1, 1), 'all')],
    'icevalkyrieshield_l2_diffuse': [((.02, .1, .47, .68), 'all'), ((.66, 0, 1, 1), 'all')],
    'giantmagic_bottlel2_diffuse': [((0, .25, .82, 1), 'all')],
    'earthgiant_armorl1_diffuse': [((0, .3, .34, 1), 'all'), ((.46, .38, 1, 1), 'all')],
    'icevalkyrie_weaponl2': [((.5, 0, 1, 1), 'all')],
    'shroomy_slingshotl2_diffuse': [((0, 0, .57, .27), 'all')],
    'upgradeweapons_01': [((.6, 0, 1, 1), 'all')],
    'alchemistbackpack_diffuse': [((.6, .38, 1, .78), 'gold')],
    # Ninjini: the blades and hilts of her first swords, not the braid around the grip.
    'giantmagic_swordl1_diffuse': [((0, 0, .335, 1), 'all'), ((.33, 0, 1, .25), 'all'), ((.33, .68, .9, 1), 'all')],
    # Fright Rider: his later spears, not their ropes and skulls.
    'undeadriderweaphonl2_diffuse': [((0, 0, .76, 1), 'all')],
    'undeadriderweaphonl3_diffuse': [((0, 0, 1, .5), 'all')],
    # A barrel full of scrap: its pipes, springs and plates, not the piece of wood; and the hoops of the barrel.
    'barreljunk': [((0, 0, 1, .655), 'all'), ((0, .655, .12, 1), 'all'), ((.445, .655, 1, 1), 'all'), ((.12, .92, .445, 1), 'all')],
    'junkbarrel': [((0, 0, 1, .075), 'all')],
    # The bowls on chains in the fairy's room, not the candles in them.
    'ship_fairyrm_lamps_01': [((0, 0, 1, .4), 'all'), ((.33, .4, 1, .62), 'all'), ((0, .62, 1, 1), 'all')],
    # A crate of gears: its frame and the gears, not the wood in the frame.
    'troll_box_gears': [((0, 0, .585, .115), 'all'), ((0, .115, .127, .528), 'all'), ((.455, .115, .585, .528), 'all'),
                        ((0, .528, .585, .64), 'all'), ((.595, .215, 1, .64), 'all'), ((0, .64, 1, 1), 'all')],
    # The cups and saucers of the Mabu, painted in a corner of their cupboard.
    'mabu_hutch': [((0, 0, .088, .145), 'all')],
    # Sprocket's tank, not herself in it.
    'steampunk_tankl3_diffuse': [((0, .22, .65, 1), 'all'), ((.65, .43, 1, 1), 'all')],
})


# Diffuse textures of water surfaces, and of the puddles Thumpback leaves. Not of falls, foam and glimmer, which are layers over them.
WATER = {'waterd', 'watersplash_footprint'}
# Of what shines through the cracks of the texture over it, where that one is clear.
GLOWS = {'greenplasma'}
# Light that runs over the texture under it, as on the disc of a jump pad.
SHINES = {'glow_streak', 'glow_streak_red'}
# What shines by its own light: how strongly, against how bright its texture is. The lava's is dark, the game lays it
# twice over itself. Red, green, blue: rock beside lava is red in the game, not yellow.
LIT = {'lava': (26, 18, 16), 'crystal_edges': (0.25, 0.25, 0.25)}
# The pictures of shiny balls that stand for what surfaces mirror, by how their names begin: those of eyes, glass and
# gems, whose coat is clear, and those of metals.
CLEAR = ('specrim_eye', 'specrim_bigeye', 'cyclopseye', 'glassesspec', 'glassenv', 'gem_env', 'lightmap3_spec_gem', 'rimcrystal', 'gel')
METALLIC = ('rim_metal', 'rimmetal', 'metalenv', 'metal_env', 'metalbot_rims', 'metalrim', 'metaldull_env', 'metal_blue_pocky_env')

# Those of wet or furry skin, whose contrast is that of metal.
SKIN = {'whale_reflection', 'rimsoft3', 'spyro1', 'longgray'}

# Paint without metal under a ball of METALLIC: feathers.
FEATHERS = {'phoenixdragon_diffuse'}


def smoothstep(low, high, x):
    t = np.clip((x - low) / (high - low), 0, 1)
    return t * t * (3 - 2 * t)


def tiles(image):
    """Whether the opposite edges match about as well as neighbouring rows and columns do."""
    def matches(a):
        inside = np.abs(np.diff(a, axis=0)).mean()
        return np.abs(a[0] - a[-1]).mean() <= 2.5 * inside + 1e-3
    return matches(image), matches(np.swapaxes(image, 0, 1))


def slopes(normal):
    """Height differences per texel to the right and down. The game's pixel shaders compute
    N = -(2 alpha - 1) T + (2 green - 1) B + z N, with T and B along +u and +v (checked on the
    meshes of a captured frame)."""
    x, y = -(normal[..., 3] * 2 - 1), normal[..., 1] * 2 - 1
    z = np.sqrt(np.clip(1 - x * x - y * y, 0.04, 1))
    return -x / z, -y / z


def integrate(right, down, wrap_y, wrap_x):
    """The height whose slopes fit best (least squares, Frankot-Chellappa). Mirrored where the
    texture does not tile, so that opposite edges don't pull at each other."""
    height, width = right.shape
    if not wrap_x:
        right, down = np.hstack([right, -right[:, ::-1]]), np.hstack([down, down[:, ::-1]])
    if not wrap_y:
        right, down = np.vstack([right, right[::-1]]), np.vstack([down, -down[::-1]])
    # Central differences, which is what a slope at a texel's centre means.
    u = 1j * np.sin(2 * np.pi * np.fft.fftfreq(right.shape[1]))[None, :]
    v = 1j * np.sin(2 * np.pi * np.fft.fftfreq(right.shape[0]))[:, None]
    power = np.abs(u) ** 2 + np.abs(v) ** 2
    lost = power < 1e-9  # flat and the finest checkerboard: no slope tells their height
    power[lost] = 1
    spectrum = (np.conj(u) * np.fft.fft2(right) + np.conj(v) * np.fft.fft2(down)) / power
    spectrum[lost] = 0
    return np.real(np.fft.ifft2(spectrum))[:height, :width]


def angle_error(relief, right, down):
    """Median angle in degrees between the normals of the height map and the game's."""
    r = (np.roll(relief, -1, 1) - np.roll(relief, 1, 1)) / 2
    d = (np.roll(relief, -1, 0) - np.roll(relief, 1, 0)) / 2
    dot = (r * right + d * down + 1) / np.sqrt((r * r + d * d + 1) * (right**2 + down**2 + 1))
    return float(np.degrees(np.median(np.arccos(np.clip(dot[1:-1, 1:-1], -1, 1)))))


def details(image):
    """The image without its large shapes (larger than about a sixteenth of it)."""
    picture = Image.fromarray(image.astype('f4'))
    small = (max(picture.width // 16, 1), max(picture.height // 16, 1))
    return image - np.asarray(picture.resize(small, Image.BOX).resize(picture.size, Image.BILINEAR))


def inside_out(relief, diffuse, path):
    """Painters make gaps dark: a relief whose deep parts are the bright ones is inside out. Where
    the colour doesn't tell, what holds for most of the game's level and other textures decides."""
    a, b = details(relief).ravel(), details(diffuse[..., :3].mean(-1)).ravel()
    spread = a.std() * b.std()
    match = ((a - a.mean()) * (b - b.mean())).mean() / spread if spread > 1e-9 else 0.0
    return match < 0 if abs(match) > 0.2 else path.lower().startswith('levels/')


def roughness_map(exponent, specular, shape):
    n = np.full(shape, max(exponent, 0.1))
    if specular is not None:
        # Shinier where the artists painted more specular, by at most four times either way.
        level = specular[..., :3].max(-1)
        n = n * np.clip((level + 0.02) / (level.mean() + 0.02), 0.25, 4)
    # Phong with exponent n is about as wide as Blinn-Phong with 4n; GGX alpha = sqrt(2 / (4n + 2)).
    return np.sqrt(np.sqrt(2 / (4 * n + 2)))


def metal_map(name, diffuse):
    kind = METAL.get(name)
    if not kind:
        return np.zeros(diffuse.shape[:2])
    if kind == 'all':
        return np.ones(diffuse.shape[:2])
    if isinstance(kind, list):
        result = np.zeros(diffuse.shape[:2])
        height, width = result.shape
        for (left, top, right, bottom), pick in kind:
            part = np.s_[int(top * height):int(np.ceil(bottom * height)), int(left * width):int(np.ceil(right * width))]
            red_over_blue = diffuse[part][..., 0] - diffuse[part][..., 2]
            gold, blue = smoothstep(0.3, 0.45, red_over_blue), smoothstep(0.1, 0.2, -red_over_blue)
            result[part] = 1 if pick == 'all' else np.maximum(gold, blue) if pick == 'blue' else gold
        return result
    small = Image.fromarray((diffuse[..., :3] * 255).astype('u1'))
    size = small.size
    blurred = small.resize((size[0] // 4, size[1] // 4), Image.BOX).resize(size, Image.BILINEAR)
    c = np.asarray(blurred) / 255.0
    top, low = c.max(-1), c.min(-1)
    saturation = (top - low) / np.maximum(top, 1e-3)
    if kind == 'armor':
        # Bone and cloth: pale, warm and light, and in patches. What is so only where gold meets blue is a thin line.
        warm = smoothstep(0, 0.03, c[..., 0] - c[..., 1]) * smoothstep(0.02, 0.06, c[..., 1] - c[..., 2])
        pale = smoothstep(0.1, 0.15, saturation) * smoothstep(0.55, 0.42, saturation) * smoothstep(0.25, 0.4, top) * warm
        patches = Image.fromarray((pale * 255).astype('u1'))
        wide = max(size) // 64 | 1
        for part in (ImageFilter.MaxFilter, ImageFilter.MinFilter, ImageFilter.MinFilter, ImageFilter.MaxFilter):
            patches = patches.filter(part(max(wide, 3)))
        return 1 - np.asarray(patches) / 255.0
    if kind == 'dark':
        return smoothstep(0.55, 0.4, top)
    if kind == 'iron':  # nearly black, so that only its colour tells it from the wood
        return smoothstep(0.42, 0.3, saturation) * smoothstep(0.02, 0.05, top)
    if kind == 'grey':
        return smoothstep(0.32, 0.2, saturation) * smoothstep(0.1, 0.2, top)
    yellow = c[..., 1] / np.maximum(c[..., 0], 1e-3)  # brown wood has less green than gold
    return smoothstep(0.5, 0.58, saturation) * smoothstep(0.7, 0.76, yellow) * smoothstep(0.45, 0.55, top) * (c[..., 0] > c[..., 2])


def load(folder, key, size=None):
    path = os.path.join(folder, key + '.dds')
    if not key or not os.path.exists(path):
        return None
    image = Image.open(path).convert('RGBA')
    if size and image.size != size:
        image = image.resize(size, Image.BILINEAR)
    return np.asarray(image) / 255.0


def make(source, target):
    previews = os.path.join(target, 'previews', os.path.basename(os.path.normpath(source)))
    os.makedirs(previews, exist_ok=True)
    names, paths = {}, {}
    for line in open(os.path.join(source, 'images.tsv')):
        key, path = line.split('\t')[:2]
        paths.setdefault(key, path)
        names.setdefault(key, path.split('/')[-1].rsplit('.', 1)[0].lower())
    uses = collections.defaultdict(list)
    for line in open(os.path.join(source, 'materials.tsv')):
        diffuse, normal, specular, exponent = line.rstrip('\n').split('\t')
        uses[diffuse].append((normal, specular, float(exponent)))

    def most_common(values):
        return collections.Counter(values).most_common(1)[0][0] if values else ''

    report = open(os.path.join(previews, 'report.tsv'), 'w')
    report.write('key\tname\texponent\theight texels\tangle error\tinside out\troughness\tmetal\n')
    count, seen = 0, set()
    lit = {key: LIT[name] for key, name in names.items() if name in LIT and 'sunsphere' not in paths[key].lower()}
    for key, strength in lit.items():  # in eighths
        with open(os.path.join(target, key + '.gmat'), 'wb') as file:
            file.write(struct.pack('<4sIIfI4B', b'GMAT', 1, 1, 0, 10, *(round(s * 8) for s in strength), 255))
    for key, name in names.items():
        kind = 7 if name in SKIN else 4 if name.startswith(CLEAR) else 5 if name.startswith(METALLIC) else 0
        if kind:
            with open(os.path.join(target, key + '.gmat'), 'wb') as file:
                file.write(struct.pack('<4sIIfI4B', b'GMAT', 1, 1, 0, kind, 255, 255, 255, 255))
    for key, bindings in sorted(uses.items(), key=lambda item: names.get(item[0], '')):
        if key in lit:
            continue
        name = names.get(key, key)
        normal_key = most_common([n for n, _, _ in bindings if n and names.get(n) != 'normalflat'])
        specular_key = most_common([s for _, s, _ in bindings if s and names.get(s) != 'black'])
        if not normal_key and not specular_key and name not in METAL and name not in WATER | GLOWS | SHINES | GLOW.keys():
            continue  # nothing to make a map from
        diffuse = load(source, key)
        if diffuse is None:
            continue
        if name in GLOWS | SHINES:
            with open(os.path.join(target, key + '.gmat'), 'wb') as file:  # one texel: its average colour
                file.write(struct.pack('<4sIIfI4B', b'GMAT', 1, 1, 0, 3 if name in GLOWS else 8, *np.round(diffuse[..., :3].mean((0, 1)) * 255).astype(int), 255))
            continue
        # As large as the most detailed of the three.
        size = max((Image.open(os.path.join(source, k + '.dds')).size
                    for k in (key, normal_key, specular_key)
                    if k and os.path.exists(os.path.join(source, k + '.dds'))),
                   key=lambda s: s[0] * s[1])
        diffuse = load(source, key, size)
        specular = load(source, specular_key, size)
        exponent = most_common([e if e >= 0 else EXPONENT.get(name, DEFAULT_EXPONENT) for _, _, e in bindings])
        shape = diffuse.shape[:2]

        relief, error = np.zeros(shape), 0.0
        normal = load(source, normal_key)
        if normal is not None:
            right, down = slopes(normal)
            wrap_y, wrap_x = tiles(normal[..., [1, 3]])
            relief = integrate(right, down, wrap_y, wrap_x)
            error = angle_error(relief, right, down)
            if relief.shape != shape:  # texels of the output size
                scale = size[0] / relief.shape[1]
                relief = np.asarray(Image.fromarray(relief.astype('f4')).resize(size, Image.BILINEAR)) * scale
        turned = normal is not None and bool(inside_out(relief, diffuse, paths.get(key, '')))
        if turned:
            relief = -relief
        # The extremes are a few steep texels: they are cut to keep the steps fine.
        low, high = np.percentile(relief, [0.2, 99.8])
        texels = max(high - low, 0.0)
        level = np.clip((relief - low) / texels, 0, 1) if texels > 1e-3 else np.ones(shape)
        rough = roughness_map(exponent, specular, shape)
        metal = metal_map(name, diffuse)

        packed = np.stack([level, rough, metal, 1 - glow_map(name, diffuse)], -1)
        packed = np.round(packed * 255).astype('u1')
        with open(os.path.join(target, key + '.gmat'), 'wb') as file:
            # "GMAT", width, height, texels from the lowest (0) to the highest (255) height, 1 if the
            # normal map is inside out, 2 for water (3: see GLOWS, 4: CLEAR, 5: METALLIC, 7: SKIN, 8: SHINES, 9: FEATHERS, 10: LIT), then RGBA8 rows: height, roughness, metal,
            # 255 less how much it glows.
            file.write(struct.pack('<4sIIfI', b'GMAT', size[0], size[1], texels, 2 if name in WATER else 9 if name in FEATHERS else turned))
            file.write(packed.tobytes())
        label = name if name not in seen else f'{name}_{key[:4]}'
        seen.add(name)
        for channel, suffix in enumerate(('height', 'roughness', 'metal')):
            Image.fromarray(packed[..., channel]).save(os.path.join(previews, f'{label}_{suffix}.png'))
        report.write(f'{key}\t{name}\t{exponent:g}\t{texels:.1f}\t{error:.1f}\t{int(turned)}\t{rough.mean():.2f}\t'
                     f'{metal.mean():.2f}\n')
        count += 1
    print(count, 'materials')


def test():
    y, x = np.mgrid[0:128, 0:128] * 2 * np.pi / 128
    truth = 3 * np.sin(2 * x) * np.cos(3 * y) + np.cos(x + y)
    for cut, wrap in ((slice(None), True), (slice(5, 101), False)):
        h = truth[cut, cut]
        right = ((np.roll(truth, -1, 1) - np.roll(truth, 1, 1)) / 2)[cut, cut]
        down = ((np.roll(truth, -1, 0) - np.roll(truth, 1, 0)) / 2)[cut, cut]
        z = 1 / np.sqrt(1 + right**2 + down**2)
        normal = np.zeros(h.shape + (4,))
        normal[..., 3], normal[..., 1] = (right * z + 1) / 2, (-down * z + 1) / 2
        got = integrate(*slopes(normal), wrap, wrap)
        assert np.abs((got - got.mean()) - (h - h.mean())).max() < (0.01 if wrap else 0.35)
    bumps, light = truth, np.repeat(truth[..., None], 3, -1)
    assert not inside_out(bumps, light, 'levels/a') and inside_out(-bumps, light, 'models/a')
    r = [roughness_map(n, None, (1, 1))[0, 0] for n in (1, 7, 20)]
    assert r[0] > r[1] > r[2] and 0 < r[2]
    print('ok')


if __name__ == '__main__':
    if sys.argv[1:] == ['--test']:
        test()
    elif len(sys.argv) == 3:
        make(sys.argv[1], sys.argv[2])
    else:
        sys.exit(__doc__)
