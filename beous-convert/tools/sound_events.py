"""Write data/sound_events.txt: the Java sound of each Bedrock sound event.

Sounds that depend on the block (hit, place, doors, buttons) or that a mob has under the same name
("ambient" of a cow is entity.cow.ambient) are worked out in src/sounds.rs and are not listed here.
A row is "event java_sound" or "event@entity java_sound".
"""

from pathlib import Path

DATA = Path(__file__).resolve().parents[1] / "data"

EVENTS = """
chest.open block.chest.open
chest.closed block.chest.close
door.open block.wooden_door.open
door.close block.wooden_door.close
trapdoor.open block.wooden_trapdoor.open
trapdoor.close block.wooden_trapdoor.close
fence_gate.open block.fence_gate.open
fence_gate.close block.fence_gate.close
button.click_on block.stone_button.click_on
button.click_off block.stone_button.click_off
pressure_plate.click_on block.metal_pressure_plate.click_on
pressure_plate.click_off block.metal_pressure_plate.click_off
power.on block.lever.click
power.off block.lever.click
shulkerbox.open block.shulker_box.open
shulkerbox.closed block.shulker_box.close
enderchest.open block.ender_chest.open
enderchest.closed block.ender_chest.close
block.barrel.open block.barrel.open
block.barrel.close block.barrel.close
piston.in block.piston.contract
piston.out block.piston.extend
block.click block.dispenser.dispense
block.click.fail block.dispenser.fail
attach block.tripwire.attach
detach block.tripwire.detach
power.on.sculk_sensor block.sculk_sensor.clicking
power.off.sculk_sensor block.sculk_sensor.clicking_stop
block.sculk_sensor.place block.sculk_sensor.place
block.sculk_shrieker.place block.sculk_shrieker.place
charge.sculk block.sculk.charge
chime.amethyst_block block.amethyst_block.chime
fizz block.fire.extinguish
item.fizz block.fire.extinguish
extinguish.fire block.fire.extinguish
extinguish.candle block.candle.extinguish
ambient.candle block.candle.ambient
ignite item.flintandsteel.use
fire block.fire.ambient
water block.water.ambient
lava block.lava.ambient
lava.pop block.lava.pop
portal block.portal.ambient
portal.travel block.portal.travel
block.furnace.lit block.furnace.fire_crackle
block.bell.hit block.bell.use
block.enchanting_table.use block.enchantment_table.use
random.anvil_use block.anvil.use
smithing_table.use block.smithing_table.use
potion.brewed block.brewing_stand.brew
beacon.activate block.beacon.activate
beacon.ambient block.beacon.ambient
beacon.deactivate block.beacon.deactivate
beacon.power block.beacon.power_select
conduit.activate block.conduit.activate
conduit.ambient block.conduit.ambient
conduit.attack block.conduit.attack.target
conduit.deactivate block.conduit.deactivate
conduit.short block.conduit.ambient.short
chorusgrow block.chorus_flower.grow
chorusdeath block.chorus_flower.death
bubble.up block.bubble_column.upwards_ambient
bubble.upinside block.bubble_column.upwards_inside
bubble.down block.bubble_column.whirlpool_ambient
bubble.downinside block.bubble_column.whirlpool_inside
bubble.pop block.bubble_column.bubble_pop
drip.lava.pointed_dripstone block.pointed_dripstone.drip_lava
drip.water.pointed_dripstone block.pointed_dripstone.drip_water
cauldron_drip.lava.pointed_dripstone block.pointed_dripstone.drip_lava_into_cauldron
cauldron_drip.water.pointed_dripstone block.pointed_dripstone.drip_water_into_cauldron
tilt_down.big_dripleaf block.big_dripleaf.tilt_down
tilt_up.big_dripleaf block.big_dripleaf.tilt_up
pick_berries.cave_vines block.cave_vines.pick_berries
block.sweet_berry_bush.pick block.sweet_berry_bush.pick_berries
block.sweet_berry_bush.hurt entity.player.hurt_sweet_berry_bush
block.turtle_egg.attack entity.zombie.destroy_egg
block.turtle_egg.break entity.turtle.egg_break
block.turtle_egg.crack entity.turtle.egg_crack
block.turtle_egg.hatch entity.turtle.egg_hatch
block.frog_spawn.break block.frogspawn.break
block.frog_spawn.hatch block.frogspawn.hatch
block.bamboo_sapling.place block.bamboo_sapling.place
block.scaffolding.climb block.scaffolding.step
insert block.chiseled_bookshelf.insert
insert_enchanted block.chiseled_bookshelf.insert.enchanted
pickup block.chiseled_bookshelf.pickup
pickup_enchanted block.chiseled_bookshelf.pickup.enchanted
place_item block.shelf.place_item
single_swap block.shelf.single_swap
multi_swap block.shelf.multi_swap
activate block.shelf.activate
deactivate block.shelf.deactivate
activate@creaking entity.creaking.activate
deactivate@creaking entity.creaking.deactivate
deactivate@copper_golem entity.copper_golem_become_statue
open block.eyeblossom.open
open_long block.eyeblossom.open_long
close block.eyeblossom.close
close_long block.eyeblossom.close_long
break_pot block.decorated_pot.break
shatter_pot block.decorated_pot.shatter
place_in_water block.dried_ghast.place_in_water
state_change block.dried_ghast.transition
creaking_heart_spawn block.creaking_heart.spawn
creaking_heart_spawn@creaking entity.creaking.spawn
geyser_eruption_start block.potent_sulfur.geyser_eruption
geyser_eruption_active block.potent_sulfur.geyser_eruption_active
geyser_continuous_eruption_start block.potent_sulfur.geyser_continuous_eruption
geyser_continuous_eruption_active block.potent_sulfur.geyser_continuous_eruption_active
trial_spawner.charge_activate block.trial_spawner.ominous_activate
ominous_item_spawner.about_to_spawn_item block.trial_spawner.about_to_spawn_item
ominous_item_spawner.spawn_item block.trial_spawner.spawn_item
ominous_item_spawner.spawn_item_begin block.trial_spawner.spawn_item_begin
particle.soul_escape.loud particle.soul_escape
particle.soul_escape.quiet particle.soul_escape
ambient.cave ambient.cave
ambient.weather.the_end_light_flash weather.end_flash
raid.horn event.raid.horn
apply_effect.bad_omen event.mob_effect.bad_omen
apply_effect.raid_omen event.mob_effect.raid_omen
apply_effect.trial_omen event.mob_effect.trial_omen
bottle.fill item.bottle.fill
bottle.empty item.bottle.empty
bottle.dragonbreath item.bottle.fill_dragonbreath
bucket.empty.water item.bucket.empty
bucket.empty.lava item.bucket.empty_lava
bucket.empty.fish item.bucket.empty_fish
bucket.empty.land_animal item.bucket.empty_sulfur_cube
bucket.empty.powder_snow item.bucket.empty_powder_snow
bucket.fill.water item.bucket.fill
bucket.fill.lava item.bucket.fill_lava
bucket.fill.fish item.bucket.fill_fish
bucket.fill.land_animal item.bucket.fill_sulfur_cube
bucket.fill.powder_snow item.bucket.fill_powder_snow
brush item.brush.brushing.generic
brush_completed item.brush.brushing.sand.complete
copper.wax.on item.honeycomb.wax_on
copper.wax.off item.axe.wax_off
scrape item.axe.scrape
drink.honey item.honey_bottle.drink
ominous_bottle.end_use item.ominous_bottle.dispose
lodestone_compass.link_compass_to_lodestone item.lodestone_compass.lock
crossbow.loading.start item.crossbow.loading_start
crossbow.loading.middle item.crossbow.loading_middle
crossbow.loading.end item.crossbow.loading_end
crossbow.quick_charge.start item.crossbow.quick_charge_1
crossbow.quick_charge.middle item.crossbow.quick_charge_2
crossbow.quick_charge.end item.crossbow.quick_charge_3
item.trident.hit item.trident.hit
item.enchant.lunge1 item.spear.lunge_1
item.enchant.lunge2 item.spear.lunge_2
item.enchant.lunge3 item.spear.lunge_3
mace.heavy_smash_ground item.mace.smash_ground_heavy
armor.break_wolf item.wolf_armor.break
armor.crack_wolf item.wolf_armor.crack
armor.repair_wolf item.wolf_armor.repair
lead.leash item.lead.tied
lead.unleash item.lead.untied
lead.break item.lead.break
leashknot.place item.lead.tied
leashknot.break item.lead.untied
bow entity.arrow.shoot
bow.hit entity.arrow.hit
bullet.hit entity.shulker_bullet.hit
break entity.item.break
drop.slot entity.item.pickup
pop entity.item.pickup
plop@chicken entity.chicken.egg
lay_egg entity.turtle.lay_egg
lay_spawn entity.frog.lay_spawn
launch entity.firework_rocket.launch
blast entity.firework_rocket.blast
large.blast entity.firework_rocket.large_blast
twinkle entity.firework_rocket.twinkle
explode entity.generic.explode
explode@lightning_bolt entity.lightning_bolt.impact
thunder entity.lightning_bolt.thunder
wind_charge.burst entity.wind_charge.wind_burst
breeze_wind_charge.burst entity.breeze.wind_burst
fang entity.evoker_fangs.attack
fuse entity.tnt.primed
fuse@creeper entity.creeper.primed
thorns enchant.thorns.hit
teleport entity.enderman.teleport
levelup entity.player.levelup
burp entity.player.burp
eat entity.generic.eat
drink entity.generic.drink
throw entity.snowball.throw
throw@iron_golem entity.iron_golem.attack
throw@witch entity.witch.throw
splash entity.generic.splash
splash@player entity.player.splash
swim entity.generic.swim
fall.small entity.generic.small_fall
fall.small@player entity.player.small_fall
fall.big entity.generic.big_fall
fall.big@player entity.player.big_fall
attack.nodamage entity.player.attack.nodamage
attack.strong entity.player.attack.strong
attack.strong@ravager entity.ravager.attack
attack.critical entity.player.attack.crit
mob.player.hurt_drown entity.player.hurt_drown
mob.player.hurt_freeze entity.player.hurt_freeze
mob.player.hurt_on_fire entity.player.hurt_on_fire
mob.armor_stand.place entity.armor_stand.place
mob.pig.death entity.pig.death
mob.armadillo.brush entity.armadillo.brush
mob.armadillo.scute_drop entity.armadillo.scute_drop
mob.husk.convert_to_zombie entity.husk.converted_to_zombie
mob.hoglin.converted_to_zombified entity.hoglin.converted_to_zombified
converted_to_zombified entity.piglin.converted_to_zombified
convert_to_drowned entity.zombie.converted_to_drowned
convert_to_stray entity.skeleton.converted_to_stray
convert_to_frog entity.tadpole.grow_up
convert_mooshroom entity.mooshroom.convert
elderguardian.curse entity.elder_guardian.curse
remedy entity.zombie_villager.cure
unfect entity.zombie_villager.converted
glow_squid.ink_squirt entity.glow_squid.squirt
squid.ink_squirt entity.squid.squirt
shear entity.sheep.shear
milk entity.cow.milk
milk.screamer entity.goat.screaming.milk
milk_suspiciously entity.mooshroom.suspicious_milk
saddle entity.horse.saddle
saddle@pig entity.pig.saddle
saddle@strider entity.strider.saddle
saddle@nautilus item.nautilus_saddle_equip
saddle@zombie_nautilus item.nautilus_saddle_equip
saddle_in_water item.nautilus_saddle_underwater_equip
unsaddle item.saddle.unequip
mount@happy_ghast entity.happy_ghast.harness_goggles_down
attach@happy_ghast entity.happy_ghast.harness_goggles_down
detach@happy_ghast entity.happy_ghast.harness_goggles_up
item_given entity.allay.item_given
item_taken entity.allay.item_taken
item_thrown entity.allay.item_thrown
dash_ready entity.camel.dash_ready
dash_ready@camel_husk entity.camel_husk.dash_ready
pre_ram entity.goat.prepare_ram
pre_ram.screamer entity.goat.screaming.prepare_ram
ram_impact entity.goat.ram_impact
ram_impact.screamer entity.goat.screaming.ram_impact
horn_break entity.goat.horn_break
ambient.screamer entity.goat.screaming.ambient
hurt.screamer entity.goat.screaming.hurt
death.screamer entity.goat.screaming.death
add.chest@donkey entity.donkey.chest
add.chest@mule entity.mule.chest
add.chest@llama entity.llama.chest
add.chest@trader_llama entity.llama.chest
heavy.step entity.horse.step_wood
armor entity.horse.armor
armor@llama entity.llama.swag
armor@trader_llama entity.llama.swag
admire@piglin entity.piglin.admiring_item
ambient@ender_dragon entity.ender_dragon.ambient
ambient@mooshroom entity.cow.ambient
hurt@mooshroom entity.cow.hurt
death@mooshroom entity.cow.death
ambient.tame@cat entity.cat.ambient
ambient.tame@allay entity.allay.ambient_with_item
ambient.aggressive@panda entity.panda.aggressive_ambient
ambient.worried@panda entity.panda.worried_ambient
ambient.pollinate@bee entity.bee.pollinate
ambient.in.air@breeze entity.breeze.idle_air
ambient@breeze entity.breeze.idle_ground
angry@warden entity.warden.angry
attack@fox entity.fox.bite
attack@iron_golem entity.iron_golem.attack
attack@dolphin entity.dolphin.attack
break.block@wither entity.wither.break_block
boost@pig entity.pig.ambient
cant_breed@panda entity.panda.cant_breed
cast.spell@evoker entity.evoker.cast_spell
celebrate@pillager entity.pillager.celebrate
charge@breeze entity.breeze.charge
charge@vex entity.vex.charge
death.mid.volume@wither entity.wither.death
death.to.zombie entity.villager.death
drink@wandering_trader entity.wandering_trader.drink_potion
drink.milk entity.wandering_trader.drink_milk
drink@witch entity.witch.drink
explode@ender_dragon entity.generic.explode
fly@parrot entity.parrot.fly
growl@wolf entity.wolf.growl
haggle@villager entity.villager.trade
haggle@wandering_trader entity.wandering_trader.trade
haggle.yes@villager entity.villager.yes
haggle.yes@wandering_trader entity.wandering_trader.yes
haggle.no@villager entity.villager.no
haggle.no@wandering_trader entity.wandering_trader.no
hurt.reduced@armadillo entity.armadillo.hurt_reduced
hurt.reduced@wolf item.wolf_armor.damage
irongolem.crack entity.iron_golem.damage
irongolem.repair entity.iron_golem.repair
jump_to_block entity.frog.long_jump
mad@ender_dragon entity.ender_dragon.growl
mad@zombified_piglin entity.zombified_piglin.angry
mad@fox entity.fox.aggro
mad@enderman entity.enderman.scream
mob.warning@polar_bear entity.polar_bear.warning
pant@wolf entity.wolf.pant
presneeze@panda entity.panda.pre_sneeze
purr@cat entity.cat.purr
purreow@cat entity.cat.purreow
reflect@breeze entity.breeze.deflect
shake@wolf entity.wolf.shake
shulker.open entity.shulker.open
shulker.close entity.shulker.close
sleep@fox entity.fox.sleep
slime_landing@slime entity.slime.squish
slime_landing@magma_cube entity.magma_cube.squish
squish.big@slime entity.slime.squish
squish.big@magma_cube entity.magma_cube.squish
squish.small@slime entity.slime.squish_small
squish.small@magma_cube entity.magma_cube.squish_small
sonic_boom entity.warden.sonic_boom
sonic_charge entity.warden.sonic_charge
spawn@wither entity.wither.spawn
spawn@copper_golem entity.copper_golem.spawn
disappeared@wandering_trader entity.wandering_trader.disappeared
reappeared@wandering_trader entity.wandering_trader.reappeared
stun@ravager entity.ravager.stunned
takeoff@bat entity.bat.takeoff
teleport@player entity.player.teleport
teleport@shulker entity.shulker.teleport
teleport@fox entity.fox.teleport
tempt@cat entity.cat.beg_for_food
tongue entity.frog.tongue
warn@ghast entity.ghast.warn
whine@wolf entity.wolf.whine
tripod block.stone.hit
"""

# Written the same but for a prefix: "item.trident.throw", "bundle.insert", "vault.activate".
SAME = {
    "": "ambient.underwater.enter ambient.underwater.exit ui.cartography_table.take_result ui.loom.take_result "
    "ui.stonecutter.take_result item.book.put item.shield.block item.spyglass.use item.spyglass.stop_using "
    "item.trident.hit_ground item.trident.return item.trident.riptide_1 item.trident.riptide_2 item.trident.riptide_3 "
    "item.trident.throw item.trident.thunder block.beehive.drip block.beehive.enter block.beehive.exit "
    "block.beehive.shear block.beehive.work block.blastfurnace.fire_crackle block.campfire.crackle "
    "block.composter.empty block.composter.fill block.composter.fill_success block.composter.ready "
    "block.copper_bulb.turn_off block.copper_bulb.turn_on block.decorated_pot.insert block.decorated_pot.insert_fail "
    "block.end_portal.spawn block.end_portal_frame.fill block.grindstone.use block.sculk.spread "
    "block.sculk_catalyst.bloom block.sculk_shrieker.shriek block.sign.waxed_interact_fail block.smithing_table.use "
    "block.smoker.smoke block.sniffer_egg.crack block.sniffer_egg.hatch",
    "block.": "cake.add_candle crafter.craft crafter.fail pumpkin.carve respawn_anchor.ambient respawn_anchor.charge "
    "respawn_anchor.deplete respawn_anchor.set_spawn sponge.absorb straw_bed.break_leave trial_spawner.ambient "
    "trial_spawner.ambient_ominous trial_spawner.close_shutter trial_spawner.detect_player trial_spawner.eject_item "
    "trial_spawner.open_shutter trial_spawner.spawn_mob vault.activate vault.ambient vault.close_shutter "
    "vault.deactivate vault.eject_item vault.insert_item vault.insert_item_fail vault.open_shutter "
    "vault.reject_rewarded_player",
    "item.": "armor.equip_chain armor.equip_copper armor.equip_diamond armor.equip_elytra armor.equip_generic "
    "armor.equip_gold armor.equip_iron armor.equip_leather armor.equip_netherite armor.equip_wolf armor.unequip_wolf "
    "bundle.drop_contents bundle.insert bundle.insert_fail bundle.remove_one crossbow.shoot mace.smash_air "
    "mace.smash_ground",
}


def main():
    java = {r.split()[1] for r in (DATA / "sounds.txt").read_text().splitlines()}
    rows = dict(r.split() for r in EVENTS.strip().splitlines())
    rows.update({n: prefix + n for prefix, names in SAME.items() for n in names.split()})
    for material in "wooden stone copper iron golden diamond netherite".split():
        for end, sound in [("attack_hit", "attack"), ("attack_miss", "attack"), ("use", "use")]:
            kind = "spear_wood" if material == "wooden" else "spear"
            rows[f"item.{material}_spear.{end}"] = f"item.{kind}.{sound}"
    for disc in [n for n in java if n.startswith("music_disc.")]:
        rows["record." + disc.removeprefix("music_disc.")] = disc
    for i in range(8):
        rows[f"horn_call{i}"] = f"item.goat_horn.sound.{i}"
    missing = sorted(f"{e} {s}" for e, s in rows.items() if s not in java)
    if missing:
        raise ValueError("not in Java: " + ", ".join(missing))
    text = "".join(f"{e} {s}\n" for e, s in sorted(rows.items()))
    (DATA / "sound_events.txt").write_text(text, encoding="utf-8", newline="\n")
    print(f"{len(rows)} sound events")


if __name__ == "__main__":
    main()
