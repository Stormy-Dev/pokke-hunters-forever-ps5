# Puts the free fonts and the HD text next to a program (mhf_psp_copy_fonts in CMakeLists.txt).
# Usage: cmake -DSOURCE_DIR=<project> -DNOTO=<NotoSansJP-Regular.otf> -DDEST=<program dir>/fonts -P copy_fonts.cmake
# Programs built in the same folder (the homebrew tests) share one fonts/ and finish linking at the same time; the lock
# keeps their copies apart, which copy_directory_if_different on its own does not (it failed now and then).
file(MAKE_DIRECTORY ${DEST})
file(LOCK ${DEST}.lock GUARD PROCESS TIMEOUT 120) # next to fonts/, whose files package_release.py checks
file(COPY ${SOURCE_DIR}/third_party/fonts/liberation-sans/LiberationSans-Regular.ttf
          ${SOURCE_DIR}/third_party/fonts/liberation-sans/LICENSE DESTINATION ${DEST})
configure_file(${NOTO} ${DEST}/NotoSansJP-Regular.otf COPYONLY) # rewritten only when different
configure_file(${SOURCE_DIR}/third_party/fonts/noto-sans-jp/LICENSE ${DEST}/LICENSE-NotoSansJP COPYONLY)
file(COPY ${SOURCE_DIR}/assets/hd-text/ DESTINATION ${DEST}/hd-text)
