// Includes code from Stranded Together 2 by TrollTaylor, https://github.com/TrollTaylor/stranded-together-2
// Copyright (C) 2026 TrollTaylor and contributors, GPL-3.0. Used here, changed for this mod: the names and files of 18 characters (players_bodies.cpp). Details: THIRD-PARTY-NOTICES.txt.
#pragma once
#include <array>
#include <cstdint>
#include <cstring>
#include <string_view>
#include <utility>
#include <nmmintrin.h>

namespace ds2coop::castload {

// Full-body resources only. Hair, Sam, room props and unrecognized keys stay excluded.
constexpr bool SceneBody(std::string_view key) {
    return key == "4300EE03119F469EB6ADE646D2F4AF34" || key == "9CB6593854824D7C91375F86CDD18FF3";
}

// Bodies found in the game files, never seen in a cutscene (tools/re/char_find.py, 2026-12-22; docs/re/playable-characters.md):
// a small resource with one key that depends on a body-sized skeleton. The name says whose skeleton it shares ("?": a guess
// until worn). Listed for Load and Wear like the others; their files are the two smallest that hold them.
struct ScanBody {
    std::string_view key, name, file1, file2;
};
// Named from their texture paths (docs/re/playable-characters.md, 2026-12-22 research); the hair, hands, ship, vehicles,
// BT and backpack the first scan also found are left out (not people: they cannot follow your moves).
constexpr ScanBody kScanBodies[] = {
    // Worn and named by the owner (test 19:28, 2026-12-22): a cutscene model of the epilogue file. Worn alone: it has its own
    // hair, and Sam's BB pod stays on (the owner, 2026-12-22, after the merge with the 1st guess and the extra hair).
    {"274AECAE4C6E487E96F3F1A4275DA35B", "Tomorrow, porter suit (epilogue file, spoiler)", "0A7B523074D9451AB4CA85785823ABBE", ""},
    {"434F3D2118C146ED8F2EBB755EA75457", "Tomorrow, future hair (porter suit file)", "0A7B523074D9451AB4CA85785823ABBE", ""},
    // Named by the owner in the list, seen only in cutscenes: wearable from their files (graph rows, 2026-12-22).
    {"1E60380151A544788EC7605F8672B280", "BT man (cutscene)", "C46FA51DD4194219A65025DA3118BB11", ""},
    {"A249EC328EE447188E7C6034568D1997", "Fragile, hurt (cutscene)", "C46FA51DD4194219A65025DA3118BB11", ""},
    {"8C005513693C4296BC8F410158025EC6", "Lockne (cutscene)", "C46FA51DD4194219A65025DA3118BB11", ""},
    {"AC9EEFE673F24778AE6644D32BC9CA8A", "M\xC3\xA5lingen, Mama (cutscene)", "D3EB3FD624444437B89E2C245C311A2F", "C46FA51DD4194219A65025DA3118BB11"},
    {"7F6F4A780BEB4BF3B0A5B98C073575AF", "Neil Vana, suit (cutscene)", "1F9AEBFB6C5B4E1FB78466237A004345", "E6196ED60F1746D4AFE077501FA71AB9"},
    {"9C953BC527564A7E9B73862753DC3C7C", "Lucy, pregnant (cutscene)", "291C02AB863A4BC0855180B57EA555EA", ""},
    {"F5950ADD8CEC490FB3C116B370F2B472", "Suit jacket, T-posed (cutscene)", "291C02AB863A4BC0855180B57EA555EA", ""},
    {"FE728FE29E004B169DBCF97A5619F2BB", "Man with no face, like Neil (cutscene)", "695EA7ACC4EE466E80105906DC0E932E", ""},
    {"035CCE8E22174201A5E1B68D1DF4AAEA", "Quarantine NPC (cutscene)", "695EA7ACC4EE466E80105906DC0E932E", ""},
    {"C81855471982491F88DEB83E5861BD70", "Quarantine NPC 2 (cutscene)", "695EA7ACC4EE466E80105906DC0E932E", ""},
    {"3EA7E2DDC7B6457FA18479E35628EDF2", "Blue dress only (cutscene)", "5E9DDE2514594098B30FD1F5D02AEF78", ""},
    {"ABADA337436B4CC9BC2E6A285F9031AA", "Random NPC (cutscene)", "C72A219D596C4EAD924D5FF31583A09B", ""},
    {"CCBEEBFCAC5E495E9F53492236450CC0", "Flowers (cutscene)", "1F9AEBFB6C5B4E1FB78466237A004345", ""},
    {"D17514E001F7429286EEEBA6B265E1B1", "Neil Vana (cutscene)", "1F9AEBFB6C5B4E1FB78466237A004345", ""},
    {"7380CEDB41B04C98AF269C6C84602713", "Dead soldier NPC (cutscene)", "AFB30850C3174733971E6C09DC9762C3", ""},
    {"8D4BA9208B68440A9DEB6D2242B5A290", "Baby brace? (cutscene)", "78B17E7CF5554579A9E581A7C27AB558", ""},
    {"592ADF8F8DE344B88834BFA330220CBF", "Man NPC (cutscene)", "D3EB3FD624444437B89E2C245C311A2F", ""},
    {"CA9741E357AC4BAEA9F9D66D0BC99F3F", "Baby in white covers (cutscene)", "C52B0E1CD73346E6AC7B96C201659E41", ""},
    {"48A477531D314300A14DD6422D7B0916", "Sam, DHV clothes (cutscene)", "B66B8151D9A54A959018594B03607E9D", ""},
    {"FA0C4C1380A145A3A7C0BD01264CA173", "Tomorrow, porter suit? (epilogue file, spoiler; 1st guess)", "0A7B523074D9451AB4CA85785823ABBE", ""},
    {"176DAB96BD1242B5B2C6FF28653E6A47", "Tomorrow, porter suit? (epilogue file, spoiler; 2nd guess)", "0A7B523074D9451AB4CA85785823ABBE", ""},
    {"656C1D9469054518AE65D6E640CD81FE", "Tomorrow, bare, tar wiped off", "A3996F2B671D4E2B838E1CBF0ABC66A7", "77E45E85F93E433A812C1D5121862700"},
    {"EB190EF586E54DB8BCC6DCE7EAF517CC", "Tomorrow, yellow coat (other hair)", "29736E8A6AD44DDF94EE5F6E419B0A90", "AABE1B26D7C445FC91A7165E414152F7"},
    {"F82E61C08D11404A946A9209935237D1", "Tomorrow, yellow coat (other face)", "02A780E3D88C42058C9297B209708DBA", "CA493F9F41CF46E29742E236E1ACD542"},
    {"E58CE8C287C1439689D0A59EC725CA24", "Tomorrow, dress in the pupa", "B9437D7B4D0B432B913579B1F1A54C05", "C52B0E1CD73346E6AC7B96C201659E41"},
    {"3B888E9E18AB44A8965062C37D148865", "Tomorrow, nirvana dress", "6B6CABA9286E42B5A3922573084B9246", "434B5AAF56A846449A808233FEEC2F32"},
    {"E8D3CD44D56F4453AB4D7B4D431E86EF", "Fragile, porter suit variant 1", "1EC8CC9170F44E75A1B4F5BD5AE89B2B", "90CDACF2140F4D04B877D2D87186CD6C"},
    {"D5467405E4BF4A7A99335546F42EF2B3", "Fragile, porter suit variant 2", "3662F65400644354A9C03B49F7B6983A", "6CCAC7545A824F86AE7B87D7EDB5356E"},
    {"657B4B3DA918415FA5467EC96FD6A2E5", "Fragile, coat variant", "11B8B1BB02D64FD4968CAB6E3C8BEC06", "ED1D450A45D94B5AA89EFCAE47575FAF"},
    {"F1EAF46304274482A6256861E63F1359", "Fragile, no jacket, arms bandaged", "2C141BB328C44E4A87F7A46CD6E6147F", "3C5955705A9242E5BB4041DF49036DCB"},
    {"A746F60411C04A169F69F8401A008B78", "Fragile, no jacket, arms bandaged (other face)", "61D6EC3ADB754C25836491FECED8BF63", "9DBD506758434BC8AEEF9ACE082CDA49"},
    {"023D096EF3E347FDA46E5E1B97976235", "Fragile, yellow jacket", "9DE050A0D8454079A040F16F1D65397F", "006646507FA04F1EAF9C59A4968202D9"},
    {"1C98B3CD14514615B77D70DF8058CCA9", "Rainy, hooded look?", "57B24372EDB84A94A5929D86F77AB3C8", "266805ABAA5E4A9BA845D4BE484375DE"},
    {"48D608879F514905828E6F7C9ED6A9E1", "Lucy, coat (flashback?)", "7DC5A0367DAA4DF39171D344A9426617", "2271AFBBD01040F8B9BD30C6F6771E7C"},
    {"901B561CF4BB43F1ADFAE62BF5CE04D9", "Caped, hooded figure?", "78B17E7CF5554579A9E581A7C27AB558", "1B9019DE7BB74166A8952F74C0431F4B"},
    {"43CE3DD9F69743CA803636BFC6773962", "Deadman, jacket and shirt", "9DBD506758434BC8AEEF9ACE082CDA49", "EF657F7284044B52B5F53EC8940C53E2"},
    {"5647E1A5969F492ABD60780BE19832C2", "Heartman, mech frame", "7DED5531DFA941F2AACFCAF71B73A197", "0DD3D7154BF04FB0970EBF2A2C529857"},
    {"7F4012480A1740418492F9DD3F6B8846", "Heartman, yellow jacket?", "7FA7A774FDA24A4A815CC38B9CFA1201", "A3996F2B671D4E2B838E1CBF0ABC66A7"},
    {"20DC218FC35B45DFA4FFD6252B173E12", "Die-Hardman, yellow jacket", "7FA7A774FDA24A4A815CC38B9CFA1201", "A3996F2B671D4E2B838E1CBF0ABC66A7"},
    {"C48C0D1DCD82440A8A00F5429569032A", "Tarman, yellow jacket", "7FA7A774FDA24A4A815CC38B9CFA1201", "A3996F2B671D4E2B838E1CBF0ABC66A7"},
    {"9FCE4842807244E384E8AA72D756B7F6", "Dollman, yellow jacket", "7FA7A774FDA24A4A815CC38B9CFA1201", "A3996F2B671D4E2B838E1CBF0ABC66A7"},
    {"720D3E6A66374323ABEAD20D720CEF8C", "Higgs, outer clothes", "BFF1645874CC4ABFA2D7B992405B7C6B", "78B17E7CF5554579A9E581A7C27AB558"},
    // Named and with their files from Stranded Together 2 0.2.1 (THIRD-PARTY-NOTICES.txt); not worn here yet.
    {"F7F1AA61430C4C5995B4B47654F9846F", "Sam, casual clothes (ST2)", "852B0F13D9094ADC969683E765CF4689", ""},
    {"C00826D75BE1479C8C1A0B9D03695F15", "Sam, at home (ST2)", "2BD4D68640A411EDA378B4969171402E", ""},
    {"F0F5EE0923D64152AA581084DA6B2DC0", "Sam, long coat (ST2)", "D7D821BFFA274F74868EB75059E6675E", ""},
    {"0337E4B2018948BD90DBD40B2BEF4619", "Sam, Bridges uniform (ST2)", "B83EFE02D39E42918F3B537357736E33", ""},
    {"619A36B2C81D475D903C370B0C4599C2", "Porter (ST2)", "51F224FA4E5243BFBF0DBEBE8245F3B9", ""},
    {"01288911640E458285E1AADF1A655861", "Fragile, coat and beret (ST2)", "15880E8EE14D4606A7622EDA2DAF0162", ""},
    {"BD2F1C37E38C4108A8DC8C16424DDFED", "Die-Hardman, usual clothes (ST2)", "7FA7A774FDA24A4A815CC38B9CFA1201", ""},
    {"3965F4355C71447488CC5FC98CC9FBEE", "The Doctor (ST2)", "AF5EE6C4F6374433BAA2E98953C1D7B3", ""},
    {"4AA565F4F480462E9EE6BCD0655EEDDB", "Charlie (ST2)", "4AEAF56A207D4CF4A5C18CC332A12FF4", ""},
    {"2D8566E1B41B47D098476183E0558569", "The President (ST2)", "C5163487C1F64FC797362065EB6209F1", ""},
    {"931DA66DD1D14DC5A1DF39EEC5FDC980", "Lucy (ST2)", "EC47F8B781684D799148262067CC10A9", ""},
    {"7F969FF04A024272A8BD64B98C97703F", "Amelie (ST2)", "3A32D390FFF94D7686A67D816BC3DCF4", ""},
    {"A69BA39007CB4537B4FD27E73FF7A228", "Higgs, armor (ST2)", "968E4BA4C58A4F4BB1E6B80F799AD89A", ""},
    {"B732779298574D209AA7B76650A9D60C", "The Adventurer (ST2)", "58C556B593C741D48DF6D32166E639F3", ""},
    {"A03CBD986DFB43189F18DE4CBD9F946F", "The Pizza Chef (ST2)", "20FDD81E2D5C4FBBBAD463035E0E899F", ""},
    {"072FAB1377864DA2B67F2EAAD399EE85", "Bridges guard (ST2)", "80B0F90BEA174370BF49664798F3906D", ""},
    {"9BA92D4A0E2D4E3EA93F91AC72020E21", "Bandit (ST2)", "06AD5F23BCE1478CAFD51DD899D6C05F", ""},
    {"17DA31CD37FC486F906D72308DA65DC6", "Ghost mech (ST2)", "E3F43DFA89B749329115896B13BA3EBB", ""},
    // The people at the terminals, each in the file of the station (docs/re/station-people.md): the first four of 44, to be looked at.
    {"EBE3AA240A124CD7806D5AD3591FE207", "Bianca North (station)", "34A22E490A5849E6A1649C22D9F79BAF", ""},
    {"A05EDD00062749CE9DE7302E3AF9F605", "La Madre (station)", "E42B552F5933475AA1B2162E8D955B03", ""},
    {"5337D267F2C8435F88483BBCD3ADF70D", "Old Oz (station)", "FFE8E34C5131438C8107F34324F05A14", ""},
    {"E4EB2671AD6844E1A505457B27041624", "Samson Hook (station)", "D038D466AA9A435094F6AFC7B64848FA", ""},
};
// The test (docs/tests.json) of a person from a station, null for everybody else.
constexpr const char* StationTest(std::string_view key) {
    return key == "EBE3AA240A124CD7806D5AD3591FE207" ? "station-bianca" : key == "A05EDD00062749CE9DE7302E3AF9F605" ? "station-madre" :
           key == "5337D267F2C8435F88483BBCD3ADF70D" ? "station-oz" : key == "E4EB2671AD6844E1A505457B27041624" ? "station-samson" : nullptr;
}

// The game files that hold a character's resource, by the streaming graph (tools/re/cast_scan.py, docs/re/
// playable-characters.md 2026-12-20): asked for in this order until one is taken. Empty: only its cutscene brings it.
constexpr std::array<std::string_view, 2> CastFiles(std::string_view key) {
    if (key == "4EE1C9B80E374DB99D3E08E0508643A9")  // Deadman
        return {"536F1586AF864310BD29A7B34481C5C6", "99397D799A7E40CF8293E9F3D2C60E1C"};
    if (key == "0CD8A21390A2477AADF9A33BABF5790E")  // Fragile, porter suit
        return {"79EB5AE09AF742EC9D68EDC9BBA4638B", "2AF0A7ACF3B148E4BD9DACF073049683"};
    if (key == "46A82508E4A24D5BAF58CF95A93AD4EC")  // Neil Vana
        return {"85F2D64BB46549639D5737038D6C312E", "7DC5A0367DAA4DF39171D344A9426617"};
    if (key == "FBD60D3F8B72445484FA95A3F731D7DE") return {"7DED5531DFA941F2AACFCAF71B73A197"};  // Heartman
    if (key == "B9F51E5498534FEBB7AF37EE04BC2CEF") return {"3CB122C5AB85441B8E9B1725BDB5B3C6"};  // Tarman
    if (key == "4327A3D692E545208FAB95DDD3CB54DD") return {"58DA3620A99A4CB8B1E1E85394B09F04"};  // Fragile, coat
    if (key == "085C24049A354D2A8EE30E351D7BD269") return {"79EB5AE09AF742EC9D68EDC9BBA4638B"};  // Rainy, yellow coat
    if (key == "0D1B229206FF4445A6EB695B8BA8045C") return {"4B7DCE3A1EB744B6857EBAB16BAA9B47"};  // Tomorrow, yellow coat
    if (SceneBody(key))  // Rainy, Tomorrow
        return {"D38E3A252CD14EA4AD6D47BADFFF04C6", "30C00C2292C64AFE97BC1DA6B1813D04"};
    for (const ScanBody& b : kScanBodies)
        if (key == b.key) return {b.file1, b.file2};
    return {};
}

// What the Settings tab offers (the owner, 2026-12-25): each character once, then its looks. Named from the owner's own notes
// on each model. Left out, still in the Debug tab: Fragile's gray top (a hole at the neck), Dollman (gear, not a person), the
// samurai (too big), the ghost mech (no head), the same look twice, parts, and people nobody has looked at. "Others": people with one look.
// Fragile's porter suits and Rainy's hooded look since 2026-12-28: their legs are straight now. The looks of one character stand together; an empty key is yourself.
struct Look {
    std::string_view key, who, look;
};
inline constexpr Look kLooks[] = {
    {"", "Sam", "Yourself"},
    {"48A477531D314300A14DD6422D7B0916", "Sam", "DHV clothes"},
    {"F7F1AA61430C4C5995B4B47654F9846F", "Sam", "Casual clothes"},
    {"F0F5EE0923D64152AA581084DA6B2DC0", "Sam", "Long coat"},
    {"C00826D75BE1479C8C1A0B9D03695F15", "Sam", "At home"},
    {"0337E4B2018948BD90DBD40B2BEF4619", "Sam", "Bridges uniform"},
    {"4327A3D692E545208FAB95DDD3CB54DD", "Fragile", "Coat and hat"},
    {"023D096EF3E347FDA46E5E1B97976235", "Fragile", "Yellow jacket"},
    {"A249EC328EE447188E7C6034568D1997", "Fragile", "Hurt"},
    {"0CD8A21390A2477AADF9A33BABF5790E", "Fragile", "Porter suit"},
    {"9CB6593854824D7C91375F86CDD18FF3", "Tomorrow", "Gray top, white shorts"},
    {"0D1B229206FF4445A6EB695B8BA8045C", "Tomorrow", "Yellow jacket, white skirt"},
    {"EB190EF586E54DB8BCC6DCE7EAF517CC", "Tomorrow", "Yellow jacket, hood up"},
    {"F82E61C08D11404A946A9209935237D1", "Tomorrow", "Yellow jacket, hood down"},
    {"656C1D9469054518AE65D6E640CD81FE", "Tomorrow", "Long dress, barefoot"},
    {"E58CE8C287C1439689D0A59EC725CA24", "Tomorrow", "Dress, dirty"},
    {"3B888E9E18AB44A8965062C37D148865", "Tomorrow", "Dress, tar stains"},
    {"274AECAE4C6E487E96F3F1A4275DA35B", "Tomorrow", "Porter suit (spoiler)"},
    {"4300EE03119F469EB6ADE646D2F4AF34", "Rainy", "Yellow clothes"},
    {"085C24049A354D2A8EE30E351D7BD269", "Rainy", "Yellow jacket"},
    {"1C98B3CD14514615B77D70DF8058CCA9", "Rainy", "Hooded"},
    {"4EE1C9B80E374DB99D3E08E0508643A9", "Deadman", "Lab coat"},
    {"43CE3DD9F69743CA803636BFC6773962", "Deadman", "Black suit"},
    {"BD2F1C37E38C4108A8DC8C16424DDFED", "Die-Hardman", "Usual clothes"},
    {"20DC218FC35B45DFA4FFD6252B173E12", "Die-Hardman", "Yellow jacket"},
    {"FBD60D3F8B72445484FA95A3F731D7DE", "Heartman", "Usual clothes"},
    {"7F4012480A1740418492F9DD3F6B8846", "Heartman", "Yellow jacket"},
    {"720D3E6A66374323ABEAD20D720CEF8C", "Higgs", "Hooded and masked"},
    {"A69BA39007CB4537B4FD27E73FF7A228", "Higgs", "Armor"},
    {"48D608879F514905828E6F7C9ED6A9E1", "Lucy", "Coat"},
    {"9C953BC527564A7E9B73862753DC3C7C", "Lucy", "Pregnant"},
    {"931DA66DD1D14DC5A1DF39EEC5FDC980", "Lucy", "Usual clothes"},
    {"8C005513693C4296BC8F410158025EC6", "Lockne", "Usual clothes"},
    {"AC9EEFE673F24778AE6644D32BC9CA8A", "M\xC3\xA5lingen", "Usual clothes"},
    {"46A82508E4A24D5BAF58CF95A93AD4EC", "Neil Vana", "Usual clothes"},
    {"7F6F4A780BEB4BF3B0A5B98C073575AF", "Neil Vana", "Suit"},
    {"B9F51E5498534FEBB7AF37EE04BC2CEF", "Tarman", "Usual clothes"},
    {"C48C0D1DCD82440A8A00F5429569032A", "Tarman", "Yellow jacket"},
    {"7F969FF04A024272A8BD64B98C97703F", "Amelie", "Usual clothes"},
    {"619A36B2C81D475D903C370B0C4599C2", "Others", "Porter"},
    {"A03CBD986DFB43189F18DE4CBD9F946F", "Others", "Pizza Chef"},
    {"B732779298574D209AA7B76650A9D60C", "Others", "The Adventurer"},
    {"3965F4355C71447488CC5FC98CC9FBEE", "Others", "The Doctor"},
    {"4AA565F4F480462E9EE6BCD0655EEDDB", "Others", "Charlie"},
    {"9BA92D4A0E2D4E3EA93F91AC72020E21", "Others", "Bandit"},
    {"072FAB1377864DA2B67F2EAAD399EE85", "Others", "Bridges guard"},
};
// Sam's own things that stay on a character you wear, one bit each (docs/re/worn-looks.md).
enum Piece : std::uint8_t { kGlasses = 1, kHat = 2, kGloves = 4, kExoskeleton = 8, kBoots = 16, kHood = 32 };

// All of them, always, but his boots: they go through most characters' own shoes (the owner, 2026-12-26).
inline constexpr std::uint8_t kKept = kGlasses | kHat | kGloves | kExoskeleton | kHood;

// The switches in the Debug tab (the owner, 2026-12-27: for boots on every look) are kept in ds2coop-gear.txt with this bit: the
// numbers of older builds have none and are not read, some left only the hat on.
inline constexpr std::uint32_t kPicked = 128;
constexpr std::uint32_t SavedPieces(std::uint8_t switched) { return (kKept ^ switched) | kPicked; }
constexpr std::uint8_t SwitchedPieces(std::uint32_t saved) {
    return saved & kPicked ? static_cast<std::uint8_t>((saved ^ kKept) & (kKept | kBoots)) : std::uint8_t{0};
}

// What of it stays on this character: not the rain hood on Rainy, she needs none (the owner, 2026-12-27).
constexpr std::uint32_t KeptOn(std::string_view key, std::uint32_t pieces) {
    const bool rainy = key == "4300EE03119F469EB6ADE646D2F4AF34" || key == "085C24049A354D2A8EE30E351D7BD269" ||
                       key == "1C98B3CD14514615B77D70DF8058CCA9";
    return rainy ? pieces & ~std::uint32_t{kHood} : pieces;
}

// Which piece of a character is its hair, off under a hat or a raised hood: its number on the slider "Hide one piece", found by
// the owner (2026-12-26). 0: not found, or none. Not the mesh number: those repeat within one character.
constexpr int HairPiece(std::string_view key) {
    constexpr std::pair<std::string_view, int> kHair[] = {
        {"023D096EF3E347FDA46E5E1B97976235", 1},   // Fragile, yellow jacket
        {"4327A3D692E545208FAB95DDD3CB54DD", 3},   // coat
        {"A249EC328EE447188E7C6034568D1997", 2},   // hurt
        {"9CB6593854824D7C91375F86CDD18FF3", 3},   // Tomorrow, gray top
        {"0D1B229206FF4445A6EB695B8BA8045C", 28},  // the three yellow jackets
        {"EB190EF586E54DB8BCC6DCE7EAF517CC", 28},
        {"F82E61C08D11404A946A9209935237D1", 28},
        {"656C1D9469054518AE65D6E640CD81FE", 7},   // long dress
        {"E58CE8C287C1439689D0A59EC725CA24", 1},   // dress, dirty
        {"3B888E9E18AB44A8965062C37D148865", 3},   // dress, tar stains
        {"274AECAE4C6E487E96F3F1A4275DA35B", 1},   // porter suit
        {"0CD8A21390A2477AADF9A33BABF5790E", 4},   // Fragile, porter suit (2026-12-28)
    };
    for (const auto& [look, piece] : kHair)
        if (look == key) return piece;
    return 0;
}

// Null: a model worn from the Debug tab that the list leaves out.
constexpr const Look* LookOf(std::string_view key) {
    for (const Look& l : kLooks)
        if (l.key == key) return &l;
    return nullptr;
}

// The game files that hold a vehicle's resource (docs/re/vehicles.md, 2026-12-21). `resident`: a file of hundreds of MB the
// game loads itself at the start; used only when it is in, never asked for.
struct VehicleFile {
    std::string_view file;
    bool resident = false;
};
// The file that holds the player's wearable parts (2026-12-22: the 5 a partner wore that the other game had not loaded, cap,
// glasses and clothes, are all in one graph row, 2923, under this root and the resident F1E00CD5).
inline constexpr std::string_view kPartsFile = "2210B8BF8E0342B385EFE3B8BDB17E43";
constexpr VehicleFile VehicleFileOf(std::string_view key) {
    if (key == "754F6FBA03094C1F940BCCF5B2B3C2FD") return {"607A3BAA75C14159A0545B52B18B2D7E"};  // the truck
    if (key == "95EC3FF363C54F2FAED85134F0E324D4" ||  // the tri-cruiser
        key == "D844F7DE7AA24FCAA49F12930F494D91" ||  // the MULEs' truck
        key == "5F31ED24BAD5471382403F33993D64EF")    // the floating carrier (DSVehicleCoffin)
        return {"F1E00CD52CEB47ABBEF6DA078C90A56D", true};
    return {};
}

// The short name of a whole character from its line in ds2coop-cast.txt ("Deadman: full body - .?AVEntityResource@@,
// 80-joint skeleton, ..."); empty for parts (hair, skirts, cover models), things and unnamed ones: the short list
// leaves those out (the owner, 2026-12-20: too many entries).
constexpr std::string_view CastName(std::string_view label) {
    const auto end = label.find(" - ");
    if (end == std::string_view::npos || label.find("80-joint") == std::string_view::npos) return {};
    const auto name = label.substr(0, end);
    for (std::string_view no : {".?AV", "parent of", "A head", "heart", " only", "NPC", "Talking"})
        if (name.find(no) != std::string_view::npos && !(no == "heart" && name.find("Heart") != std::string_view::npos)) return {};
    return name;
}

constexpr bool AllowRoomCast(std::string_view key, unsigned joints, bool scene, bool connected) {
    return scene && !connected && joints == 80 && SceneBody(key);
}

struct FileRecord {
    std::int32_t index = -1;
    std::uint8_t bytes[0x21]{};
};

// The loader the streaming manager made (its constructor 0x26C7060 stores it there, its requests read it).
inline constexpr std::uintptr_t kManagerLoader = 0x578;

// Only use the loader observed on the request thread. Never infer authority from an
// unrelated map reachable via a pointer in the manager. All reads can fail.
template <typename Read>
bool LookupFile(const void* manager, const std::uint8_t (&key)[16], FileRecord& out, Read read) {
    auto get = [&](std::uintptr_t base, std::uintptr_t offset, auto& value) {
        return base && base <= UINTPTR_MAX - offset - sizeof(value) &&
               read(reinterpret_cast<const void*>(base + offset), &value, sizeof(value));
    };
    std::uintptr_t loader{}, owner{}, entries{};
    std::uint32_t slots{};
    if (!get(reinterpret_cast<std::uintptr_t>(manager), kManagerLoader, loader) || !get(loader, 0xC8, owner) || !get(owner, 0x120, entries) || !get(owner, 0x12C, slots) ||
        !slots || (slots & (slots - 1)) || slots > (1u << 26)) return false;
    std::uint64_t lo, hi;
    std::memcpy(&lo, key, 8);
    std::memcpy(&hi, key + 8, 8);
    const auto hash = static_cast<std::uint32_t>(_mm_crc32_u64(_mm_crc32_u64(0, lo), hi)) | 0x80000000u;
    for (std::uint32_t n = 0; n < slots && n < 512; ++n) {
        struct Entry { std::uint64_t lo, hi; std::uintptr_t value; std::uint32_t hash, pad; } e{};
        static_assert(sizeof(e) == 0x20);
        if (!get(entries, ((hash + n) & (slots - 1)) * sizeof(e), e) || !e.hash) return false;
        if (e.lo != lo || e.hi != hi) continue;
        std::uintptr_t records{};
        return e.hash == hash && get(e.value, 0, out.index) && out.index >= 0 &&
               get(loader, 0x150290, records) && get(records, std::size_t(out.index) * sizeof(out.bytes), out.bytes);
    }
    return false;
}

}  // namespace ds2coop::castload
