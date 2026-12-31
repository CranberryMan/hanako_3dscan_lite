#pragma once
#include <cstdint>
#include <fstream>
#include <stdexcept>
#include <vector>

namespace scan360 {
// One allocation and one bulk read, retaining wide Windows paths at the caller.
template<class Buffer = std::vector<uint8_t>>
Buffer ReadBuffer(std::ifstream& input) {
    input.seekg(0, std::ios::end);
    const std::streamoff length = input.tellg();
    if (length < 0) throw std::runtime_error("파일 크기를 읽을 수 없습니다.");
    Buffer result(static_cast<size_t>(length), 0);
    input.seekg(0);
    if (length && !input.read(reinterpret_cast<char*>(result.data()), length))
        throw std::runtime_error("파일을 끝까지 읽을 수 없습니다.");
    return result;
}
}
