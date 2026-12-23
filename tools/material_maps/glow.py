"""Which parts of the characters' textures glow, chosen by eye: what the artists painted as light, fire,
lava, lamps, energy and lit eyes. The game's own data has one number for a whole mesh at most.

GLOW: file name of the diffuse texture -> parts: a box (left, top, right, bottom, as shares of the
texture), what in it glows (see PICK) and how strongly. The strength is on the scale of the game's mask
for its bloom: coins 0.2, eyes 0.4, lamps 1.
"""
import numpy as np


def step(low, high, x):
    t = np.clip((x - low) / (high - low), 0, 1)
    return t * t * (3 - 2 * t)


def saturation(c):
    top = c.max(-1)
    return (top - c.min(-1)) / np.maximum(top, 1e-3)


PICK = {
    # Orange, yellow and red as bright as embers.
    'hot': lambda c: step(0.25, 0.5, c[..., 0] - c[..., 2]) * step(0.65, 0.9, c[..., 0]),
    # The yellow of lava, less of the red around it.
    'lava': lambda c: step(0.2, 0.75, c[..., 1]) * step(0.2, 0.45, c[..., 0] - c[..., 2]),
    'white': lambda c: step(0.85, 0.97, c.min(-1)),
    'bright': lambda c: step(0.6, 0.9, c.max(-1)),
    'colour': lambda c: step(0.35, 0.65, saturation(c)) * step(0.3, 0.6, c.max(-1)),
    'green': lambda c: step(0.12, 0.3, c[..., 1] - c[..., 0]) * step(0.4, 0.6, c[..., 1]),
    'gem': lambda c: step(0.02, 0.1, c[..., 1] - c[..., 0]) * step(0.4, 0.6, c[..., 1]),
    'blue': lambda c: step(0.12, 0.35, c[..., 2] - c[..., 0]) * step(0.45, 0.7, c[..., 2]),
}

ALL = (0, 0, 1, 1)
GLOW = {
    # Giants
    'giantlife_diffuse': [((.25, .6, .34, .7), 'gem', .8), ((.51, .765, .625, .835), 'blue', .9)],
    'giantlife_diffusealt': [((.27, .6, .335, .7), 'hot', .8), ((.51, .765, .625, .835), 'green', .9)],
    'earthgiant_diffuse': [((.33, .92, .58, .98), 'blue', .5)],
    'earthgiant_diffusealt': [((.33, .92, .58, .98), 'blue', .5)],
    'giantfire_diffuse': [(ALL, 'lava', .6)],
    'giantfire_dragon_diffuse': [(ALL, 'lava', .6)],
    'giantfire_squid_diffuse': [(ALL, 'lava', .6)],
    'firegiant_attbracerl1_diffuse': [(ALL, 'lava', .6)],
    'whale_diffusenew': [((.01, .39, .15, .55), 'blue', .35), ((.83, .39, .98, .55), 'blue', .35)],
    'robotgiant2_diffuse': [((.87, 0, 1, .12), 'hot', .8), ((0, .69, .075, .8), 'hot', .5)],
    'robotgiant2_diffuse_lgnd': [((.87, 0, 1, .12), 'hot', .8), ((0, .69, .075, .8), 'bright', .5)],
    'robotgiant2_rocketfist_l1': [((0, 0, .1, 1), 'hot', .7)],
    'djinibottle_diffuse': [((.55, .15, .95, .74), 'blue', .4)],
    # Air
    'goiantair_diffuse': [((.89, .02, .98, .135), 'bright', .5)],
    'eagleweapon_l3_diffuse': [((.57, .73, .77, .84), 'hot', .8)],
    'eagleweapon_l3_diffuse_lgnd': [((.59, .74, .74, .82), 'lava', .8)],
    'eaglebackpack_l2_diffuse': [((.68, .58, .97, .77), 'hot', .8)],
    'eaglebackpack_l2_diffuse_lgnd': [((.7, .6, .92, .75), 'hot', .8)],
    # Earth
    'landshark_diffuse': [(ALL, 'hot', .5), ((.02, .64, .54, 1), 'bright', .5)],
    'landsharkcolor_new': [((.3, .25, 1, 1), 'hot', .5), ((.55, .3, .95, 1), 'bright', .5)],
    'landshark_baby_diffuse': [((.4, .5, .76, .92), 'hot', .5)],
    'gemcrystalcolor': [(ALL, 'bright', .25)],
    'earthdragon_ligthhouse_diffuse': [((0, .5, .36, 1), 'bright', .5)],
    'earthdragon_shardl2': [(ALL, 'bright', .4)],
    # Fire
    'eruptor_c': [(ALL, 'lava', .6)],
    'eruptor_upgradespike_l1': [(ALL, 'lava', .6)],
    'flameknightcolor_new': [(ALL, 'hot', .6)],
    'flameknightcolor_lgnd': [((0, .2, .23, .53), 'hot', .6), ((.44, .86, .65, 1), 'hot', .6)],
    'flameknightweapons': [((0, .4, .4, 1), 'lava', .6), ((.52, .31, .72, .48), 'hot', .5), ((.81, .45, 1, .69), 'hot', .5)],
    'flameknightweapons_lgnd': [((0, .51, .39, 1), 'lava', .6)],
    'firearcher_diffuse': [((.56, .75, .63, .84), 'hot', .6)],
    'firearcherweapon_01_diffuse': [((0, .31, 1, .76), 'hot', .5)],
    'firearcherweapon_01': [((0, .31, 1, .76), 'hot', .5)],
    # Life
    'bamboo_new': [((.02, .22, .38, .33), 'hot', .6)],
    'bamboo_new_bullet': [((.02, .45, .37, .66), 'hot', .6)],
    'bamboofoliage_diffuse': [((0, .5, .37, .64), 'hot', .6)],
    'bambooweapons_2vers': [((.42, .14, .58, .54), 'hot', .6)],
    'stealthelf_diffuse': [((.87, .56, .99, .66), 'white', .4)],
    'stealthelfcolor': [((.08, .57, .17, .67), 'white', .4)],
    'stealth_elf_color_lgnd': [((.08, .57, .17, .67), 'white', .4)],
    # Magic
    'skullorc_diffuse': [((.07, .17, .17, .24), 'hot', .4)],
    'skullorc': [((.03, .16, .25, .31), 'hot', .4)],
    'tikiwizard_diffuse': [((.75, .75, 1, 1), 'green', .35)],
    'tikiwizard_diffusealt': [((.75, .75, 1, 1), 'blue', .35)],
    'staff_01': [((.33, .57, .76, 1), 'bright', .7)],
    'staff_02': [((0, .56, .425, 1), 'bright', .7)],
    'weapon_staff_l1': [(ALL, 'lava', .5)],
    'alchemistpotion_diffuse': [((0, .3, .32, .92), 'colour', .4), ((.6, 0, 1, .92), 'colour', .4)],
    # Tech
    'metaldragon_diffuse': [((.22, .47, .4, .54), 'hot', .25), ((.49, .89, .59, 1), 'hot', .8)],
    'metaldragoncolor': [((.78, .2, .99, .4), 'hot', .8), ((.9, .38, 1, .59), 'hot', .25)],
    'drillbot_diffuse': [((.41, .1, .49, .19), 'bright', .7), ((.08, .49, .15, .56), 'white', .8),
                         ((.86, .52, .935, .65), 'bright', .8), ((.82, .69, .91, .78), 'bright', .7)],
    'drillbotcolor_new': [((.17, .66, .33, .83), 'white', .8), ((.03, .42, .13, .52), 'bright', .7)],
    'steampunk_diffuse': [((.44, .21, .53, .31), 'hot', .5)],
    'steampunk_turretl1_diffuse': [((.79, .54, .92, .73), 'green', .7)],
    'steampunk_turretl2_diffuse': [((.8, .27, .94, .46), 'green', .7)],
    # Undead
    'shadowmaid_diffuse': [((.51, .49, .66, .6), 'white', .6)],
    'pandoranguard_diffuse': [((.045, .7, .16, .955), 'hot', .5), ((.76, .34, .84, .42), 'hot', .5),
                              ((.7, .68, .775, .76), 'hot', .5), ((.46, .57, .58, .79), 'hot', .5)],
    'pandoranguard': [((.58, .675, .765, .84), 'hot', .5)],
    'pandoranguardlegendary': [((.56, .675, .765, .84), 'hot', .5)],
    'ghosteater_diffuse': [((0, .57, .18, .76), 'colour', .4)],
    'ghosteater': [((.16, .0, .4, .34), 'colour', .4)],
    'spiderswarmer2color': [(ALL, 'bright', .4)],
    'undeadriderbird_diffuse': [((.21, .88, .43, .99), 'blue', .6), ((.41, .88, .68, .99), 'blue', .6),
                                ((.78, .83, .85, .93), 'blue', .6)],
    'undeadriderbody_diffuse': [((.48, .85, .72, .93), 'white', .6), ((.14, .86, .2, .91), 'bright', .5)],
}


def glow_map(name, diffuse):
    """0 to 1 for each texel."""
    result = np.zeros(diffuse.shape[:2])
    height, width = result.shape
    for (left, top, right, bottom), pick, strength in GLOW.get(name, ()):
        part = np.s_[int(top * height):int(np.ceil(bottom * height)), int(left * width):int(np.ceil(right * width))]
        result[part] = np.maximum(result[part], PICK[pick](diffuse[part][..., :3]) * strength)
    return result
