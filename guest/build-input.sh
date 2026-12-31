#!/bin/bash
# [NAME=NxInputTest] build-input.sh FOLDER [-define:NX_TEST]: compiles NxInput.dll into FOLDER, against the assemblies of the player's own copy of the game
cd "$(dirname "$0")" && FW=${RIMWORLD_ARM64:-../deps/rimworld-arm64}; O=$1/${NAME:-NxInput}.dll
[ "$O" -nt NxInput.cs ] && exit 0
CSC=$(ls -d "$(dirname "$(readlink -f "$(command -v dotnet)")")"/sdk/*/Roslyn/bincore/csc.dll | sort -V | tail -1); R=()
for r in System.Runtime System.Private.CoreLib System.Collections System.Console System.Threading System.Threading.Thread System.Runtime.InteropServices System.Runtime.Extensions System.Text.RegularExpressions \
  System.Memory Assembly-CSharp UnityStubs Waylith Waylith.Windowing; do R+=("-r:$FW/$r.dll"); done
DOTNET_CLI_TELEMETRY_OPTOUT=1 DOTNET_NOLOGO=1 dotnet "$CSC" -nologo -noconfig -nostdlib+ -unsafe+ -optimize+ -debug- -langversion:latest -nullable:disable \
  -nowarn:CS1701,CS1702,CS0436,CS0649,SYSLIB5003 -target:library $2 -out:"$O" "${R[@]}" NxInput.cs
