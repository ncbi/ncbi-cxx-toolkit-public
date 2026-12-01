#!/bin/sh
if [ -n "${XCODE_VERSION_MAJOR+set}" ]; then
    ptbini=$top_srcdir/src/build-system/project_tree_builder.ini
    base=$(sed -ne 's/^ *XCode_ThirdPartyBasePath *= *//p' "$ptbini")
    sed2="s,.*= *\\\$(XCode_ThirdPartyBasePath)\(/boost.*\),$base\\1,p"
    boost=$(sed -ne "$sed2" "$ptbini")
    DYLD_LIBRARY_PATH=$boost/lib${DYLD_LIBRARY_PATH+:$DYLD_LIBRARY_PATH}
    export DYLD_LIBRARY_PATH
fi
exec test_wgs_loader_mt "$@"
