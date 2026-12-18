#!/usr/bin/env bash
# Build and run tests/launcher (the launcher's ShaderCompiler check) with the .NET 10 SDK: DOTNET, else dotnet on the
# PATH, else the one linux/build.sh fetched (tools/dotnet). GT4_D3DCOMPILER_X64, _X86, _WINE: real DLLs to check too.
# Nothing is written into the repo: the build goes to $OUT (default $TMPDIR/gt4_launcher_test).
set -eu
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd -P)"
ROOT="$(cd "$HERE/../.." && pwd -P)"
OUT="${OUT:-${TMPDIR:-/tmp}/gt4_launcher_test}"
DOTNET="${DOTNET:-$(command -v dotnet || echo "$ROOT/tools/dotnet/dotnet")}"
[ -x "$DOTNET" ] || { echo "no dotnet: install the .NET 10 SDK, or linux/build.sh setup" >&2; exit 1; }
export DOTNET_CLI_TELEMETRY_OPTOUT=1 DOTNET_NOLOGO=1
exec "$DOTNET" run --project "$HERE/ShaderCompilerCheck.csproj" -c Release --nologo -v q \
    -p:BaseOutputPath="$OUT/bin/" -p:BaseIntermediateOutputPath="$OUT/obj/"
