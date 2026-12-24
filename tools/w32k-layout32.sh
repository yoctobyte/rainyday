#!/bin/bash
# i386 layouts of win32k's shared structures, from ReactOS's own clang-cl i386 build (0200 M2): record layouts dumped
set -e
bld=$SEVEN_CACHE/ros-2f40c31/output-clangcl-i386
t=$(mktemp -d)
printf '#include <user32.h>\n' > $t/u.c
cmd=$(cd $bld && ninja -t commands win32ss/user/user32/CMakeFiles/user32.dir/misc/dllmain.c.obj | tail -1)
cmd=$(echo "$cmd" | sed "s#/Fo[^ ]*##; s#/Fd[^ ]*##; s# [^ ]*misc[/\\\\]dllmain\.c\$# $t/u.c#; s#/showIncludes##")
(cd $bld && eval "$cmd /Zs -Xclang -fdump-record-layouts-simple" > $t/lay.txt 2>&1) || true
for s in USERCONNECT SHAREDINFO SERVERINFO USER_HANDLE_TABLE USER_HANDLE_ENTRY CLIENTINFO DESKTOPINFO WND CLS; do
  awk -v s="$s" '/^\*\*\* Dumping AST Record Layout/{p=0} $0 ~ "Type: struct _?"s"$" || $0 ~ "Type: struct _?"s" " {p=1} p' $t/lay.txt | head -4
done
wc -l $t/lay.txt; grep -c "Dumping AST Record Layout" $t/lay.txt; cp $t/lay.txt $SEVEN_OUT/lay.txt
