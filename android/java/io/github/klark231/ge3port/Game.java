package io.github.klark231.ge3port;

// What identifies this game in the user's files: the rest of the start screen is the same in every port.
// Lo que distingue a este juego en los archivos del usuario: el resto de la pantalla de inicio es igual en cada port.
final class Game {
    static final String NAME = "GOD EATER 3";
    static final long APP_ID = 0x01001C700873E000L;
    // Versions are recognised by the build ID of the ExeFS main (bytes 0x40-0x53 of the NSO header). KNOWN_BUILDS:
    // {build ID, version, size of VERSION_FILE in that version's RomFS or null}. STRICT_VERSION: only those builds
    // (ports with address-specific patches); otherwise any build of the game is accepted with a notice.
    // The ExeFS this port was made from has build C0F144F5…; its update number isn't written in it.
    static final String VERSION = "build C0F144F5";
    static final String BUILD_ID = "c0f144f5139f542ef1aedc8cdfe3425100000000";
    static final String[][] KNOWN_BUILDS = {{"c0f144f5139f542ef1aedc8cdfe3425100000000", "build C0F144F5", null}};
    static final boolean STRICT_VERSION = false;
    static final String VERSION_FILE = null;  // relative to the RomFS root (null: not checked)
    // The game reads everything under rom:/resource/ (resource/common/…, resource/target/nx/pack/mount/retail/archive…)
    static final String ROMFS_MARKER = "resource";  // relative to the RomFS root
    static final String UPDATE_MARKER = null;  // only present with the update applied (null: not checked)
    // Each GOD EATER 3 DLC is a licence only: its RomFS holds one empty data.bin (01001C700873F001 checked), the content
    // itself is in the game's RomFS. Mounted as aoc:/ with its index (title id - (APP_ID + 0x1000), aoc.cpp).
    static final String DLC_MARKER = "data.bin";  // in the root of each DLC RomFS; ? and * allowed (null: no DLC)
    // Files the ExeFS folder must contain besides main and main.npdm (the game's own libraries, loaded as they are):
    // subsdk0 is the movie player (NvMedia).
    static final String[] EXEFS_EXTRA = {"subsdk0"};
    // The whole shader pack can be made from the game files (ShaderPackBuilder: the NVN shaders in the PK archives)
    static final boolean SHADER_PACKAGE = true;

    private Game() {}
}
