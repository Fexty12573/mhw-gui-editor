#include "pch.h"
#include "BinaryWriter.h"

#include <algorithm>
#include <cstring>
#include <fstream>

BinaryWriter::BinaryWriter(const std::string& path) : m_path(path) {
}

BinaryWriter::BinaryWriter(const std::filesystem::path& path) : m_path(path) {
}

void BinaryWriter::write_raw(const void* data, size_t size) {
    if (size == 0) {
        return;
    }

    if (m_position + size > m_data.size()) {
        m_data.resize(m_position + size); // a gap left by a seek is filled with zeros, like in a file
    }

    std::memcpy(m_data.data() + m_position, data, size);
    m_position += size;
}

void BinaryWriter::write(const std::string& v, bool nullterminator) {
    write_raw(v.c_str(), v.size() + (nullterminator ? 1 : 0));
}

void BinaryWriter::write(const char* str, size_t size) {
    write_raw(str, size);
}

void BinaryWriter::seek_absolute(std::streamoff offset) {
    const auto position = offset < 0 ? static_cast<std::streamoff>(m_data.size()) + offset + 1 : offset; // Negative: seek from end
    if (position < 0) {
        throw std::runtime_error("Can't seek to a position in front of the file");
    }

    m_position = static_cast<size_t>(position);
}

void BinaryWriter::seek_relative(std::streamoff offset) {
    const auto position = static_cast<std::streamoff>(m_position) + offset;
    if (position < 0) {
        throw std::runtime_error("Can't seek to a position in front of the file");
    }

    m_position = static_cast<size_t>(position);
}

std::streampos BinaryWriter::tell() {
    return static_cast<std::streamoff>(m_position);
}

u32 BinaryWriter::tell32() {
    return static_cast<u32>(m_position);
}

size_t BinaryWriter::size() const noexcept {
    return m_data.size();
}

void BinaryWriter::finish() {
    // A link stays one, the file it leads to is replaced
    std::error_code error;
    auto target = std::filesystem::canonical(m_path, error);
    if (error) {
        target = m_path;
    }

    auto temporary = target;
    temporary += ".tmp";
    for (int i = 2; std::filesystem::exists(temporary); ++i) {
        temporary = target;
        temporary += ".tmp" + std::to_string(i);
    }

    std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
    if (!file.is_open()) {
        throw std::runtime_error("Failed to create file: " + temporary.string());
    }

    file.write(m_data.data(), static_cast<std::streamsize>(m_data.size()));
    file.close();

    std::string reason;
    if (!file) {
        reason = "not everything could be written";
    } else {
        std::filesystem::rename(temporary, target, error);
        if (!error) {
            return;
        }

        reason = error.message();
    }

    std::filesystem::remove(temporary, error);
    throw std::runtime_error("Failed to write file: " + target.string() + " (" + reason + ")");
}
