#!/bin/bash
set -e

rm -rf $DEST
mkdir -p $DEST

#### copy binary ####
cp $GITHUB_WORKSPACE/build/Throne $DEST

#### copy Throne.png ####
cp $GITHUB_WORKSPACE/res/public/Throne.png $DEST

#### copy Core ####
source "$(dirname "$0")/extract_core_artifact.sh"
cp deployment/${DEST_SUFFIX%-system-qt}/ThroneCore $DEST
rm -rf deployment/${DEST_SUFFIX%-system-qt}
bash "$(dirname "$0")/fetch_rulesets.sh" $DEST/rule-sets $GITHUB_WORKSPACE/build/srslist.h

# handle debug info
objcopy --only-keep-debug $DEST/Throne $DEST/Throne.debug
strip --strip-debug --strip-unneeded $DEST/Throne
objcopy --add-gnu-debuglink=$DEST/Throne.debug $DEST/Throne
