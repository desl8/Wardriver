// Boot screen messages.
//
// Edit this list to change the messages shown under the cat on the boot
// screen. One message per line. Each boot picks one at random.
// Keep each message short (about 100 characters or less) so it fits in two
// lines under the cat.
#pragma once
#include "cat_sprites.h"

static const char* const BOOT_MESSAGES[] = {
    "powered by car",
    "*sniff sniff* the packets are fresh",
    "miau... *yoinks your data*",
    "big kitty is always watching",
    "does this come with a side of encryption?",
    "sudo install opsec",
    "am hecker. am heck your conputer",
    "here kitty, you can has cheeseburger",
    "chatgbt hack this kitty. make no mistakes",
    "kaboom",
    "splat...", // specials
    "rigby supremacy",
    "this may continue",
    "look inside. vibrating particles.",
};

static const int BOOT_MESSAGE_COUNT =
    (int)(sizeof(BOOT_MESSAGES) / sizeof(BOOT_MESSAGES[0]));

// Messages that force a cat.
// If the chosen message contains the text on the left (ignoring case), the
// boot screen shows the cat on the right instead of a random one.
// Sprite names are the CAT_SPRITE_* names from include/cat_sprites.h: splat,
// rigby1, rigby2, plink, drool, uni, lookinside, 3f78d295d8fcaef7e2da2874529ab42f.
struct BootCatRule {
    const char* match;
    const uint16_t* cat;
};

static const BootCatRule BOOT_CAT_RULES[] = {
    { "splat...", CAT_SPRITE_splat },
    { "rigby supremacy", CAT_SPRITE_rigby2 },
    { "this may continue", CAT_SPRITE_uni },
    { "look inside. vibrating particles.", CAT_SPRITE_lookinside },
};

static const int BOOT_CAT_RULE_COUNT =
    (int)(sizeof(BOOT_CAT_RULES) / sizeof(BOOT_CAT_RULES[0]));
