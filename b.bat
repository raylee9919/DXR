@echo off
setlocal
cd "%~dp0"

call "tools/CTIME/ctime" -begin tools/CTIME/build.ctm


pushd build
call dxc ../source/shader.hlsl /T lib_6_3 /Fh ../source/shader.fxh /Vn g_compiled_shader
call cl -nologo -Od -Zi -std:c++20 -EHsc- -D_BUILD_DEBUG=1 -Fe:DXR.exe -I../source/third_party/DirectX ../source/main.cpp -link -incremental:no -opt:ref
popd


call "tools/CTIME/ctime" -end tools/CTIME/build.ctm
