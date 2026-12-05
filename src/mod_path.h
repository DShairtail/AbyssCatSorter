// mod_path.h — mod 目录（dll 所在目录）与路径工具（2026-12-04 mod 化）。
//
// 目标：可安装 mod——所有数据/日志/预设都放 <dll目录>\run\，不再依赖开发机绝对路径。
#pragma once
#include <cstddef>

// 初始化 mod 目录（DllMain 的 DLL_PROCESS_ATTACH 里调）。
void mod_dir_init(void* hmodule);
// dll 所在目录（不带结尾反斜杠）。
const char* mod_dir();
// 把相对路径（如 "run\\mewobs.log"）拼成绝对路径；返回静态池指针（32 条轮转，**仅供临时使用**，
// 不要长期保存——第 33 次调用会覆盖）。
const char* mp(const char* rel);
// 同 mp，但返回独立堆缓冲（需要长期持有的路径常量用它；调用方不必释放）。
char* mp_dup(const char* rel);
