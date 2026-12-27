#include "guide.hpp"

#include "horn_songs.hpp"
#include "mhf/psp/runtime.hpp"

#include <array>
#include <initializer_list>
#include <string>

namespace mhf::mhfu {
namespace {

// A page from its rows: a row starting with '#' is a heading.
overlay::GuidePage page(std::string name, std::string subtitle, std::initializer_list<const char *> rows) {
    overlay::GuidePage p{std::move(name), std::move(subtitle), {}};
    for (const char *r : rows) {
        const std::string text(r);
        if (!text.empty() && text[0] == '#') p.rows.push_back({true, text.substr(1)});
        else p.rows.push_back({false, text});
    }
    return p;
}

// The pages in the list's order, and each weapon class's page (fight_bot_logic.hpp's Weapon order: great sword, heavy
// bowgun, hammer, lance, sword and shield, light bowgun, dual swords, long sword, hunting horn, gunlance, bow).
constexpr std::array<int, 11> kPageOfClass = {0, 9, 4, 6, 2, 8, 3, 1, 5, 7, 10};
constexpr int kHornPage = 5;

} // namespace

std::vector<overlay::GuidePage> guide_pages() {
    // Buttons as the PSP names them (the Controls section shows the ones they are on). For every weapon: Triangle draws
    // it, Triangle while running draws with an attack, Square puts it away, Cross rolls.
    return {
        page("Great Sword", "slow, heavy, chargeable",
             {"#Attacks", "Triangle: overhead slash. Hold it to charge (three levels, the blade flashes); let go at the flash.",
              "Circle: wide side slash.", "Triangle+Circle: rising upswing.",
              "#Combos", "The three attacks chain into each other in any order; the stick turns you between hits.",
              "Side slash, upswing, side slash, upswing ... is a common loop.",
              "#Also", "R: guard with the blade (costs sharpness). SELECT: kick.",
              "Run + Triangle: draw slash, which can be charged too."}),
        page("Long Sword", "fast, long reach, spirit gauge",
             {"#Attacks", "Triangle: vertical slash. Circle: thrust. Triangle+Circle: fade slash (cuts and hops back).",
              "#Combos", "Triangle, Triangle, Circle, Triangle, then again from the start.",
              "The fade slash ends almost any combo safely.",
              "#Spirit", "Hits fill the spirit gauge. R spends it: R, R, R is the spirit combo; the third is a three-hit finish.",
              "A full gauge flashes for a while and makes you stronger. Spirit attacks do not bounce off hard parts.",
              "#Also", "No guard."}),
        page("Sword and Shield", "quick, guard, items drawn",
             {"#Attacks", "Triangle: chop (press it again for more). Circle: spin slash. Triangle+Circle: jumping slash.",
              "#Combos", "Triangle+Circle, then Triangle four times, then Circle for the spin.",
              "Roll instead of the spin to keep the loop going.",
              "#Guard", "R: guard. R+Triangle: rising slash from guard. R+Circle: guard attack.",
              "#Also", "Square uses items without putting the sword away (R+Square while guarding).",
              "Run + Triangle: leaping slash."}),
        page("Dual Swords", "very fast, demon mode",
             {"#Attacks", "Triangle: slashes (keep pressing). Circle: spin slash, to the left with the stick left.",
              "Triangle+Circle: lunging thrusts.",
              "#Demon mode", "R turns it on and off. It drains stamina all the time but makes you faster and stronger.",
              "Triangle+Circle in demon mode: Demon Dance, a long string of hits that does not bounce.",
              "#Combos", "In demon mode: Triangle four times, then Circle; or roll into Triangle and loop.",
              "#Also", "No guard. The element still works on hard parts when the blade is dull."}),
        page("Hammer", "blunt, knocks out, charge",
             {"#Attacks", "Triangle: overhead smash; three in a row end in a big upswing. Circle: side smash.",
              "#Charge", "Hold R to charge (three levels, drains stamina); you can walk while charging.",
              "Level 3 standing still: superpound. Level 3 while moving: a spin; Triangle ends it with an upswing.",
              "#Knockout", "Hits to the head can stun the monster.",
              "#Also", "No guard."}),
        page("Hunting Horn", "blunt, songs for the party",
             {"#Attacks", "Triangle: swing (stick left: the other way). Circle: forward jab. Triangle+Circle: overhead smash.",
              "Hits to the head can stun the monster.",
              "#Playing", "R starts playing (always with the first note) and stops it.",
              "While playing: Circle (or Square) plays note 1, Triangle note 2, Triangle+Circle note 3.",
              "A song plays when its notes are played in order. Cross cuts the long performance short.",
              "Self-improvement: note 1, note 1 (faster moving; again: attacks no longer bounce)."}),
        page("Lance", "thrusts, guard, hops",
             {"#Attacks", "Triangle: thrust forward. Circle: thrust upward. Up to three thrusts in a row.",
              "#Moving", "Cross: hop back. After a thrust, Cross with the stick: hop to the side or a long hop back.",
              "Up to three hops in a row.",
              "#Combos", "Triangle three times, hop aside, Triangle three times ...",
              "#Guard", "Hold R: guard (you can walk). R+Triangle or R+Circle: thrust from guard.",
              "#Charge", "Triangle+Circle: charge (drains stamina). Triangle during it: finishing thrust; Circle: stop."}),
        page("Gunlance", "thrusts, shells, guard",
             {"#Attacks", "Triangle: thrust (up to three). Triangle+Circle: upward swing; Triangle after it: diagonal thrust.",
              "Circle: fire a shell (after a thrust, in that thrust's direction).",
              "#Combos", "Triangle, Circle, Triangle, Circle ... thrusts and shells in turn.",
              "#Reload", "R+Circle while guarding, or Circle right after a step.",
              "#Wyvern's Fire", "Guard (R), then Triangle+Circle: a short wind-up, then a huge blast.",
              "It costs much sharpness and must cool down for about two minutes.",
              "#Also", "Shells cost sharpness and ignore hard parts. Cross: step back (no chained steps)."}),
        page("Light Bowgun", "mobile, rapid fire",
             {"#Shooting", "Circle: fire. Triangle: reload. Triangle+Circle: hit with the gun.",
              "R: aim through the scope (hold R and use the d-pad to aim).",
              "#Ammo", "Hold L and press Cross or Triangle to change the ammo.",
              "#Also", "Some guns fire several shots for one round of certain ammo (rapid fire).",
              "You can run with it drawn. R+Triangle+Circle draws and reloads."}),
        page("Heavy Bowgun", "slow, strong ammo",
             {"#Shooting", "Circle: fire. Triangle: reload. Triangle+Circle: hit with the gun.",
              "R: aim through the scope (hold R and use the d-pad to aim).",
              "#Ammo", "Hold L and press Cross or Triangle to change the ammo.",
              "#Also", "Moving and reloading are slow, but it takes the strongest ammo.",
              "A shield attachment guards on its own; a power barrel adds attack instead."}),
        page("Bow", "mobile, charged shots, coatings",
             {"#Shooting", "Hold Triangle to charge (up to three levels; a fourth with the Load Up skill), let go to shoot.",
              "You can move while charging. R: aim.",
              "Each charge level fires the bow's own kind of shot: rapid, pierce or scatter (see its details).",
              "#Coatings", "Triangle+Circle loads or unloads a coating (power, poison, paralysis, sleep ...).",
              "#Also", "Circle: stab with an arrow up close."}),
    };
}

overlay::GuideNow guide_now(psp::Runtime &rt) {
    overlay::GuideNow now;
    const int c = held_weapon_class(rt);
    if (c >= 0 && c < static_cast<int>(kPageOfClass.size())) now.page = kPageOfClass[static_cast<std::size_t>(c)];
    if (now.page == kHornPage) now.rows = horn_guide_rows(rt);
    return now;
}

} // namespace mhf::mhfu
