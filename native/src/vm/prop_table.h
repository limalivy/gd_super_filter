#pragma once
// 虚拟 item Map 全局静态函数指针分发注册表（纯 C++17，零堆分配求值）
// KeyHash (FNV-1a 64) -> PropBinding { getterFnPtr, a, b, c }

#include <cstdint>
#include <string_view>

#include "vm/vm.h"

namespace gdsf {
namespace vm {

using PropGetterFn = VmValue (*)(IItemDataSource& item, uint32_t a, uint32_t b, uint32_t c);

struct PropBinding {
    PropGetterFn getter = nullptr;
    uint32_t     a = 0;
    uint32_t     b = 0;
    uint32_t     c = 0;
};

// 通过 64 位 FNV-1a 属性键哈希直接分发到对应静态函数指针，按需懒求值。
// 未注册的 Key 返回 VmValue::makeUnknown()（VM 保守降级为 false）。
VmValue lookupVirtualItemProp(uint64_t keyHash, IItemDataSource& item);

// 允许运行时或未来扩展动态注册新的 item["key"] 只读属性函数指针（纯 C++ 线程安全）。
void registerDynamicItemProp(std::string_view key, PropBinding binding);

// 清理动态注册的属性（主要用于单元测试隔离）
void clearDynamicItemProps();

}  // namespace vm
}  // namespace gdsf
