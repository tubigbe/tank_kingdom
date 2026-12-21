cmake_minimum_required(VERSION 3.16)
project(tank_kingdom LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# 警告全开。这个项目是拿来练手的，编译器能替你抓的错就别留给人眼。
if(MSVC)
    set(TK_WARNINGS /W4 /utf-8)          # /utf-8 是必须的：源文件里有中文
else()
    set(TK_WARNINGS -Wall -Wextra -Wpedantic)
endif()

# ---------------------------------------------------------------------------
# 游戏本体
#
# 注意这里没有"把 src 全包进来"的写法（比如 file(GLOB ...)）：
# 显式列文件，这样加文件时必须在两处同步 —— 看起来麻烦，
# 但 GLOB 的隐藏代价是"加了新文件 CMake 不会自动重跑"，
# 会得到"明明写了代码却没编译进去"这种最难查的问题。
# ---------------------------------------------------------------------------
add_executable(tank_kingdom
    main.cpp
    src/simulation.cpp
    src/building.cpp
    src/contract.cpp
    src/map.cpp
    src/resource.cpp
    src/claim.cpp
    src/decision.cpp
    src/kingdom.cpp
    src/group.cpp
    src/resident.cpp
    src/monster.cpp
    src/fingerprint.cpp
    src/input.cpp
    src/renderer.cpp
    src/terminal.cpp
)
# 注意：rng.h 是**纯头文件**（没有 rng.cpp）。
# 理由：它的方法都很短、调用极频繁（地图生成时每格一次），
# 而且 shuffle() 是模板成员函数 —— 模板的定义本来就必须对使用点可见。

target_include_directories(tank_kingdom PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_options(tank_kingdom PRIVATE ${TK_WARNINGS})
set_target_properties(tank_kingdom PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin
)

# ---------------------------------------------------------------------------
# 自检器：不玩游戏，只验证"我以为成立的性质"是否真的成立
#   cmake --build build --target verify
#   ./build/bin/verify          跑全部
#   ./build/bin/verify 50       地图自检用 50 个种子
# 退出码非 0 表示有断言失败，可以直接接进冒烟脚本。
# ---------------------------------------------------------------------------
add_executable(verify EXCLUDE_FROM_ALL
    tools/verify.cpp
    src/simulation.cpp   # v5 Step 2：真实 tickWorld 的 400 人胜利与确定性回放门控
    src/building.cpp
    src/contract.cpp
    src/map.cpp
    src/resource.cpp
    src/claim.cpp
    src/decision.cpp
    src/kingdom.cpp
    src/group.cpp
    src/resident.cpp
    src/monster.cpp
    src/fingerprint.cpp
    src/input.cpp
    src/renderer.cpp
    src/terminal.cpp
)
target_include_directories(verify PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_options(verify PRIVATE ${TK_WARNINGS})
set_target_properties(verify PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin
)
# 约定的验证命令直接运行 build\verify.exe；保留 build\bin\verify.exe（smoke_test.ps1 默认）的同时，
# 在 verify 链接完成后同步一份到构建根目录，避免两条路径指向不同二进制。
add_custom_command(TARGET verify POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "$<TARGET_FILE:verify>" "${CMAKE_BINARY_DIR}/verify.exe"
    COMMENT "Copying verify.exe to ${CMAKE_BINARY_DIR}/verify.exe"
)

# ---------------------------------------------------------------------------
# 无头高速多场景平衡性仿真基准（Round 4/5）
#   cmake --build build --target sim_bench
#   ./build/bin/sim_bench --out <jsonPath>   写 UTF-8 基线 JSON 并打印汇总表
#   ./build/sim_bench                        构建根目录同步副本（同 verify 约定）
# 纯基线测量工具：只读 include/config.h 的默认参数，不修改任何游戏默认平衡数值。
# 无头基准与主程序共同链接 src/simulation.cpp（Game/startNewGame/tickWorld/指纹唯一真相源），
# 不链接 main.cpp、input.cpp、renderer.cpp；terminal.cpp 仍提供共享 tickWorld 事件正文所需的 displayWidth。
# ---------------------------------------------------------------------------
add_executable(sim_bench EXCLUDE_FROM_ALL
    tools/sim_bench.cpp
    src/simulation.cpp
    src/building.cpp
    src/contract.cpp
    src/map.cpp
    src/resource.cpp
    src/claim.cpp
    src/decision.cpp
    src/kingdom.cpp
    src/group.cpp
    src/resident.cpp
    src/monster.cpp
    src/fingerprint.cpp
    src/terminal.cpp
)
target_include_directories(sim_bench PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_options(sim_bench PRIVATE ${TK_WARNINGS})
set_target_properties(sim_bench PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin
)
add_custom_command(TARGET sim_bench POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "$<TARGET_FILE:sim_bench>" "${CMAKE_BINARY_DIR}/sim_bench.exe"
    COMMENT "Copying sim_bench.exe to ${CMAKE_BINARY_DIR}/sim_bench.exe"
)
