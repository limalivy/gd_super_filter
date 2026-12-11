#pragma once
// 纯 C++17 无状态规则模拟器桥接层（供 GDSuperFilter.dll 导出给桌面端 P/Invoke 调用）
// 100% 复用真实的 vm::verifyAndLoadSfbin + vm::executeProgram，确保桌面模拟与游戏内零漂移。

#include <cstddef>
#include <cstdint>
#include <string>

namespace gdsf {
namespace vm {

// 校验 .sfbin 字节码；返回 true 表示通过，false 时 outError 写入详细原因
bool verifySfbinBytes(const uint8_t* data, size_t size, std::string& outError);

// 使用真实 C++ VM 模拟执行 .sfbin；simItemJson 为模拟装备与 Mock 外部数据的 JSON 描述，
// 返回 JSON 字符串（包含 ok / error / matched / matchedRuleIndex / visibility / beam / minimap / sound / color / instructionsExecuted / statReads）
std::string simulateSfbinJson(const uint8_t* sfbin, size_t sfbinSize, const char* simItemJson);

}  // namespace vm
}  // namespace gdsf
