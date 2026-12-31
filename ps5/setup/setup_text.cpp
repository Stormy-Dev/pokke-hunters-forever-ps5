// SPDX-License-Identifier: GPL-3.0-or-later
#include "setup_text.hpp"
#include "setup_languages.hpp"

#include <iterator>

namespace mhf::ps5 {
namespace {

struct Both {
    SetupText id;
    std::string_view english, german;
};
using enum SetupText;
constexpr Both kTexts[] = {
    {searching, "Looking for your game", "Dein Spiel wird gesucht"},
    {searching_hint, "On the console and on USB drives", "Auf der Konsole und auf USB-Laufwerken"},
    {no_disc, "Your game is still missing", "Dein Spiel fehlt noch"},
    {no_disc_body, "Put the disc image (ISO) of Monster Hunter Freedom Unite in one of these places:",
     "Lege das Disc-Abbild (ISO) von Monster Hunter Freedom Unite an einen dieser Orte:"},
    {no_disc_sure, "Not every folder could be searched. In this one the disc image (ISO) is always found:",
     "Nicht jeder Ordner konnte durchsucht werden. In diesem wird das Disc-Abbild (ISO) sicher gefunden:"},
    {place_console, "On the console", "Auf der Konsole"},
    {place_usb, "On a USB drive", "Auf einem USB-Laufwerk"},
    {drives_hidden, "To use USB drives here, please update ShadowMountPlus.", "Damit USB-Laufwerke hier gehen, aktualisiere bitte ShadowMountPlus."},
    {other_games, "Other PSP games are here, but not this one yet.", "Andere PSP-Spiele sind da, dieses noch nicht."},
    {goes_on, "It goes on by itself as soon as the file is there.", "Es geht von selbst weiter, sobald die Datei da ist."},
    {textures_tip, "Do you have a texture pack? Just put it there too, as a folder or a ZIP.", "Du hast ein Texturpaket? Lege es einfach dazu, als Ordner oder ZIP."},
    {receiving, "Your game is on its way", "Dein Spiel kommt gerade an"},
    {receiving_body, "The file is still being copied. It goes on by itself when it is complete.",
     "Die Datei wird noch kopiert. Sobald sie vollständig ist, geht es von selbst weiter."},
    {receiving_so_far, "{0} so far", "Bisher {0}"},
    {step_of, "Step {0} of {1}", "Schritt {0} von {1}"},
    {check_disc, "Checking your disc", "Deine Disc wird geprüft"},
    {decrypt, "Unlocking the game", "Das Spiel wird entschlüsselt"},
    {extract, "Unpacking the game", "Das Spiel wird ausgepackt"},
    {analyse, "Getting to know the game", "Das Spiel wird untersucht"},
    {translate, "Translating the game for your PS5", "Das Spiel wird für deine PS5 übersetzt"},
    {write, "Saving", "Wird gespeichert"},
    {sharpen, "Sharpening the textures", "Texturen werden geschärft"},
    {sharpen_note, "Only needed once. Want to play already? Press Circle.", "Nur einmal nötig. Lieber schon spielen? Drücke Kreis."},
    {once, "Only needed once. After this, the game starts right away.", "Nur einmal nötig. Danach startet das Spiel sofort."},
    {update, "Setting up the update", "Das Update wird eingerichtet"},
    {update_note, "Needed once after this update. Your saves stay as they are.", "Einmal nötig nach diesem Update. Deine Spielstände bleiben, wie sie sind."},
    {a_moment, "This takes a while", "Das dauert etwas"},
    {minutes_left, "About {0} minutes left", "Noch etwa {0} Minuten"},
    {minute_left, "About a minute left", "Noch etwa eine Minute"},
    {soon, "Almost done", "Gleich fertig"},
    {copying, "Copying your game to the console", "Dein Spiel wird auf die Konsole kopiert"},
    {copying_note, "Leave the USB drive plugged in until this is done.", "Lass das USB-Laufwerk eingesteckt, bis das fertig ist."},
    {ready, "Ready!", "Fertig!"},
    {ready_body, "The game is starting.", "Das Spiel startet."},
    {ready_tile, "Its tile gets the picture from your disc.", "Die Kachel bekommt das Bild von deiner Disc."},
    {choose_disc, "Which one do you want to play?", "Welches möchtest du spielen?"},
    {choose_disc_body, "Two versions of the game are here. Your choice is remembered.", "Zwei Fassungen des Spiels sind da. Deine Wahl wird gemerkt."},
    {choose_disc_later, "To change it later: hold L1 at the start.", "Später ändern: beim Start L1 halten."},
    {disc_us, "American version", "Amerikanische Fassung"},
    {disc_eu, "European version", "Europäische Fassung"},
    {on_usb, "Your game is on a USB drive", "Dein Spiel liegt auf einem USB-Laufwerk"},
    {on_usb_body, "Copy it to the console? That needs {0}. Your file on the drive stays as it is.",
     "Auf die Konsole kopieren? Das braucht {0}. Deine Datei auf dem Laufwerk bleibt, wie sie ist."},
    {usb_copy, "Copy to the console", "Auf die Konsole kopieren"},
    {usb_copy_detail, "Then you no longer need the drive", "Danach brauchst du das Laufwerk nicht mehr"},
    {usb_later, "Not now", "Jetzt nicht"},
    {usb_later_detail, "The game cannot be played from the drive", "Vom Laufwerk aus lässt sich das Spiel nicht spielen"},
    {textures_one, "Use this texture pack?", "Dieses Texturpaket benutzen?"},
    {textures_many, "Which texture pack do you want?", "Welches Texturpaket möchtest du?"},
    {textures_body, "It makes the game's pictures sharper. Your choice is remembered.", "Es macht die Bilder des Spiels schärfer. Deine Wahl wird gemerkt."},
    {textures_use, "Use it", "Benutzen"},
    {textures_none, "Play without a pack", "Ohne Paket spielen"},
    {textures_none_detail, "The game looks as it always did", "Das Spiel sieht aus wie immer"},
    {textures_look, "How should the game look?", "Wie soll das Spiel aussehen?"},
    {textures_look_body, "You can turn it off and on in the game's menu at any time.", "Im Spielmenü lässt es sich jederzeit aus- und einschalten."},
    {textures_detailed, "AI, detailed (recommended)", "KI detailreich (empfohlen)"},
    {textures_soft, "AI, soft", "KI dezent"},
    {textures_takes, "Made here once: about {0} minutes, {1}", "Entsteht einmal hier: etwa {0} Minuten, {1}"},
    {textures_made, "Ready", "Schon fertig"},
    {textures_pack_detail, "Your texture pack", "Dein Texturpaket"},
    {textures_own, "Your own texture pack goes in {0}", "Eigenes Texturpaket: nach {0}"},
    {textures_original, "Original textures", "Originaltexturen"},
    {make_when, "When should they be made?", "Wann sollen sie entstehen?"},
    {make_too, "Make the AI textures as well?", "KI-Texturen zusätzlich machen?"},
    {make_body, "Only needed once. If you stop, it goes on from there later.", "Nur einmal nötig. Unterbrichst du, geht es später dort weiter."},
    {make_behind, "While I play", "Während ich spiele"},
    {make_behind_detail, "Play right away. They turn on by themselves when they are done", "Sofort spielen. Sie schalten sich ein, sobald sie fertig sind"},
    {make_too_detail, "Then you can switch to them in the game's menu", "Danach kannst du im Spielmenü zu ihnen wechseln"},
    {make_now, "Now", "Jetzt"},
    {make_now_detail, "Takes about {0} minutes, then the game starts", "Dauert etwa {0} Minuten, danach startet das Spiel"},
    {make_no, "No", "Nein"},
    {make_no_detail, "The game's menu has it at any time", "Im Spielmenü geht es jederzeit"},
    {icon_title, "Icon on the home screen", "Icon auf dem Startbildschirm"},
    {icon_body, "This app has an icon of its own.", "Diese App hat ein eigenes Icon."},
    {icon_use, "Use the original game icon", "Original-Icon des Spiels verwenden"},
    {icon_use_detail, "Taken from your texture pack. You can change this later.", "Kommt aus deinem Texturpaket. Du kannst das später ändern."},
    {icon_go_on, "Continue", "Weiter"},
    {hdr_title, "HDR", "HDR"},
    {hdr_body, "Your TV can show HDR.", "Dein Fernseher kann HDR."},
    {hdr_use, "Turn on HDR", "HDR einschalten"},
    {hdr_use_detail, "Brighter fire and effects. You set the brightness in the game.", "Helleres Feuer, hellere Effekte. Die Helligkeit stellst du im Spiel ein."},
    {anew, "Set the game up again?", "Spiel neu einrichten?"},
    {anew_body, "The last two starts ended early. Setting it up again may help. Your saves stay as they are.",
     "Die letzten zwei Starts endeten früh. Neu einrichten kann helfen. Deine Spielstände bleiben, wie sie sind."},
    {anew_yes, "Set it up again", "Neu einrichten"},
    {anew_yes_detail, "Then the game starts", "Danach startet das Spiel"},
    {anew_no, "Just start it", "Einfach starten"},
    {anew_no_detail, "If you closed it yourself", "Falls du es selbst geschlossen hast"},
    {drive_gone, "The USB drive is gone", "Das USB-Laufwerk ist weg"},
    {drive_gone_body, "Plug it in again, then it goes on by itself.", "Stecke es wieder ein, dann geht es von selbst weiter."},
    {drive_gone_rest, "After rest mode, unplugging it and plugging it in again helps.", "Nach dem Ruhemodus hilft es, das Laufwerk ab- und wieder anzustecken."},
    {stop, "Stop the setup?", "Einrichtung abbrechen?"},
    {stop_body, "The game cannot start without it. At the next start it begins again.", "Ohne sie kann das Spiel nicht starten. Beim nächsten Start beginnt sie von vorn."},
    {stop_copy_body, "The game on the USB drive stays as it is. You can copy it another time.", "Das Spiel auf dem USB-Laufwerk bleibt, wie es ist. Du kannst es ein andermal kopieren."},
    {stop_no, "Keep going", "Weitermachen"},
    {stop_yes, "Stop and close", "Abbrechen und schließen"},
    {stop_sharpen, "Play now?", "Schon spielen?"},
    {stop_sharpen_body, "What is done is kept. The rest can go on while you play.", "Was fertig ist, bleibt. Der Rest kann beim Spielen weiterlaufen."},
    {stop_play, "Play, and go on in the background", "Spielen und im Hintergrund weitermachen"},
    {stop_play_detail, "A little slower. They turn on by themselves when they are done", "Etwas langsamer. Sie schalten sich ein, sobald sie fertig sind"},
    {stop_wait, "Keep waiting here", "Hier weiter warten"},
    {stop_wait_detail, "The fastest way", "So geht es am schnellsten"},
    {stop_close, "Close the app", "App schließen"},
    {stop_close_detail, "It goes on from here at the next start", "Beim nächsten Start geht es hier weiter"},
    {key_play, "Play", "Spielen"},
    {key_choose, "Choose", "Auswählen"},
    {key_select, "OK", "OK"},
    {key_cancel, "Cancel", "Abbrechen"},
    {key_close, "Close", "Schließen"},
    {key_again, "Try again", "Noch einmal"},
    {key_back, "Back", "Zurück"},
};
static_assert(std::size(kTexts) == static_cast<std::size_t>(SetupText::count));
constexpr bool in_order() {
    for (std::size_t i = 0; i < std::size(kTexts); ++i) {
        if (kTexts[i].id != static_cast<SetupText>(i)) return false;
    }
    return true;
}
static_assert(in_order());

} // namespace

SetupLanguage setup_language(int console_language) {
    switch (console_language) { // SCE_SYSTEM_PARAM_LANG_*
    case 2:
    case 22: return SetupLanguage::french; // France, Canada
    case 3:
    case 20: return SetupLanguage::spanish; // Spain, Latin America
    case 4: return SetupLanguage::german;
    case 5: return SetupLanguage::italian;
    case 6: return SetupLanguage::dutch;
    case 7:
    case 17: return SetupLanguage::portuguese; // Portugal, Brazil
    case 8: return SetupLanguage::russian;
    case 16: return SetupLanguage::polish;
    default: return SetupLanguage::english;
    }
}

std::string_view setup_text(SetupText id, SetupLanguage language) {
    if (language > SetupLanguage::german) return setup_text_elsewhere(id, language);
    const Both &both = kTexts[static_cast<std::size_t>(id)];
    return language == SetupLanguage::german ? both.german : both.english;
}

std::string setup_text(SetupText id, SetupLanguage language, std::string_view first, std::string_view second) {
    const std::string_view pattern = setup_text(id, language);
    std::string out;
    for (std::size_t i = 0; i < pattern.size(); ++i) {
        if (pattern.substr(i, 3) == "{0}") out += first, i += 2;
        else if (pattern.substr(i, 3) == "{1}") out += second, i += 2;
        else out += pattern[i];
    }
    return out;
}

SetupErrorText setup_error_text(SetupErrorCode code, SetupLanguage language) {
    if (language > SetupLanguage::german) return setup_error_text_elsewhere(code, language);
    const auto say = [language](SetupErrorText english, SetupErrorText german) { return language == SetupLanguage::german ? german : english; };
    switch (code) { // no default: the compiler names a code that has no text
    case SetupErrorCode::none:
    case SetupErrorCode::stopped: break;
    case SetupErrorCode::disc_gone:
        return say({"The disc image is no longer there.", "Put it back, or plug the drive in again. Then try again."},
                   {"Das Disc-Abbild ist nicht mehr da.", "Lege es wieder hin oder stecke das Laufwerk wieder ein. Versuche es dann noch einmal."});
    case SetupErrorCode::disc_unreadable:
        return say({"The disc image cannot be read.", "Copy it again. If it is on a USB drive, try another drive."},
                   {"Das Disc-Abbild lässt sich nicht lesen.", "Kopiere es noch einmal. Liegt es auf einem USB-Laufwerk, versuche ein anderes."});
    case SetupErrorCode::disc_incomplete:
        return say({"The disc image is not complete.", "Delete the file and copy it again. Wait until the copy is finished."},
                   {"Das Disc-Abbild ist nicht vollständig.", "Lösche die Datei und kopiere sie noch einmal. Warte, bis das Kopieren fertig ist."});
    case SetupErrorCode::disc_compressed:
        return say({"The disc image is compressed.", "Turn it into a plain ISO file on a computer, then copy that one here."},
                   {"Das Disc-Abbild ist komprimiert.", "Wandle es am Computer in eine normale ISO-Datei um und kopiere diese hierher."});
    case SetupErrorCode::disc_archived:
        return say({"The disc image is still packed.", "Unpack the ZIP, RAR or 7z file on a computer, then copy the ISO file here."},
                   {"Das Disc-Abbild ist noch eingepackt.", "Entpacke die ZIP-, RAR- oder 7z-Datei am Computer und kopiere die ISO-Datei hierher."});
    case SetupErrorCode::other_game:
        return say({"This is another game.", "You need the disc image of Monster Hunter Freedom Unite (American or European version)."},
                   {"Das ist ein anderes Spiel.", "Du brauchst das Disc-Abbild von Monster Hunter Freedom Unite (amerikanische oder europäische Fassung)."});
    case SetupErrorCode::other_version:
        return say({"This version of the game does not work here.", "Use a disc image of the American or European version."},
                   {"Diese Fassung des Spiels geht hier nicht.", "Nimm ein Disc-Abbild der amerikanischen oder europäischen Fassung."});
    case SetupErrorCode::disc_changed:
        return say({"This disc image has been changed or is damaged.", "Use an unchanged one, made from your own disc."},
                   {"Dieses Disc-Abbild wurde verändert oder ist beschädigt.", "Nimm ein unverändertes, erstellt von deiner eigenen Disc."});
    case SetupErrorCode::decrypt_failed:
        return say({"The game could not be unlocked.", "Copy the disc image again, then try again. If it happens again, please report it to us."},
                   {"Das Spiel ließ sich nicht entschlüsseln.", "Kopiere das Disc-Abbild noch einmal und versuche es wieder. Passiert es erneut, melde es uns bitte."});
    case SetupErrorCode::translate_failed:
        return say({"The game could not be translated.", "Try again. If it happens again, please report it to us."},
                   {"Das Spiel ließ sich nicht übersetzen.", "Versuche es noch einmal. Passiert es wieder, melde es uns bitte."});
    case SetupErrorCode::pack_unreadable:
        return say({"The texture pack is damaged or not complete.", "Copy it again."},
                   {"Das Texturpaket ist beschädigt oder unvollständig.", "Kopiere es noch einmal."});
    case SetupErrorCode::textures_failed:
        return say({"The textures could not be sharpened.", "The game runs with the original ones. To try again: hold L1 at the start."},
                   {"Die Texturen ließen sich nicht schärfen.", "Das Spiel läuft mit den originalen. Noch einmal versuchen: beim Start L1 halten."});
    case SetupErrorCode::pack_archived:
        return say({"The texture pack is still a ZIP file.", "Unpack it on a computer and copy the folder here. The game also runs without it."},
                   {"Das Texturpaket ist noch eine ZIP-Datei.", "Entpacke es am Computer und kopiere den Ordner hierher. Das Spiel läuft auch ohne."});
    case SetupErrorCode::pack_unsafe:
        return say({"This texture pack is not safe to use.", "Delete it and get it again from its author. The game also runs without it."},
                   {"Dieses Texturpaket ist nicht sicher.", "Lösche es und hole es dir neu von seinem Autor. Das Spiel läuft auch ohne."});
    case SetupErrorCode::pack_unsupported:
        return say({"The texture pack has a password or is packed in an unusual way.", "Unpack it on a computer and copy the folder."},
                   {"Das Texturpaket hat ein Passwort oder ist ungewöhnlich gepackt.", "Entpacke es am PC und kopiere den Ordner."});
    case SetupErrorCode::drives_not_visible:
        return say({"USB drives cannot be seen here.", "Please update ShadowMountPlus, or copy the file to the console."},
                   {"USB-Laufwerke sind hier nicht zu sehen.", "Aktualisiere bitte ShadowMountPlus oder kopiere die Datei auf die Konsole."});
    case SetupErrorCode::search_cut_short:
        return say({"Not every folder could be searched.", "Put the file into the app's own folder. There it is always found."},
                   {"Nicht jeder Ordner konnte durchsucht werden.", "Lege die Datei in den Ordner der App. Dort wird sie sicher gefunden."});
    case SetupErrorCode::no_space:
        return say({"Not enough space on the console.", "Delete something you no longer need, then try again."},
                   {"Zu wenig Speicherplatz auf der Konsole.", "Lösche etwas, das du nicht mehr brauchst, und versuche es dann noch einmal."});
    case SetupErrorCode::write_failed:
        return say({"The console could not save the files.", "Restart the console and try again."},
                   {"Die Konsole konnte die Dateien nicht speichern.", "Starte die Konsole neu und versuche es noch einmal."});
    }
    return {};
}

std::string setup_size(std::uint64_t bytes, SetupLanguage language) {
    constexpr std::uint64_t kMega = 1000 * 1000;
    const std::uint64_t megabytes = bytes / kMega + (bytes % kMega != 0 ? 1 : 0);
    if (megabytes < 1000) return std::to_string(megabytes) + " MB";
    const std::uint64_t tenths = (megabytes + 99) / 100;
    return std::to_string(tenths / 10) + (language != SetupLanguage::english ? "," : ".") + std::to_string(tenths % 10) + " GB";
}

} // namespace mhf::ps5
