#include "pch.h"
#include "BinaryReader.h"

#include <algorithm>
#include <fstream>

BinaryReader::BinaryReader(const std::string& path) : BinaryReader(std::filesystem::path(path)) {
}

BinaryReader::BinaryReader(const std::filesystem::path& path) {
	std::ifstream file(path, std::ios::binary | std::ios::ate);
	if (!file.is_open()) {
		throw std::runtime_error("Failed to open file: " + path.string());
	}

	m_data.resize(static_cast<size_t>(file.tellg()));
	file.seekg(0, std::ios::beg);
	if (!m_data.empty() && !file.read(m_data.data(), static_cast<std::streamsize>(m_data.size()))) {
		throw std::runtime_error("Failed to read file: " + path.string());
	}
}

void BinaryReader::set_state(std::ios_base::iostate state) {
	m_state |= state;

#ifdef _DEBUG
	if (fail()) {
		throw std::ios_base::failure("Read outside of the file");
	}
#endif
}

void BinaryReader::read_raw(void* out, size_t size) {
	if (fail()) {
		return;
	}

	if (m_position > static_cast<std::streamoff>(m_data.size()) || size > m_data.size() - static_cast<size_t>(m_position)) {
		set_state(std::ios_base::eofbit | std::ios_base::failbit);
		return;
	}

	if (size != 0) {
		std::memcpy(out, m_data.data() + m_position, size);
		m_position += static_cast<std::streamoff>(size);
	}
}

std::string BinaryReader::read_string(std::streamsize length) {
	std::string result;
	result.resize(length + 1); // +1 for null terminator
	read_raw(result.data(), static_cast<size_t>(length));
	return result;
}

std::string BinaryReader::read_string() {
	if (fail()) {
		return {};
	}

	if (m_position >= static_cast<std::streamoff>(m_data.size())) {
		set_state(std::ios_base::eofbit | std::ios_base::failbit);
		return {};
	}

	const auto begin = m_data.begin() + m_position;
	const auto end = std::find(begin, m_data.end(), '\0');
	m_position = end - m_data.begin();

	if (end == m_data.end()) {
		set_state(std::ios_base::eofbit);
	} else {
		++m_position;
	}

	return { begin, end };
}

void BinaryReader::read_bytes(std::span<uint8_t> buffer) {
	read_raw(buffer.data(), buffer.size());
}

std::string BinaryReader::abs_offset_read_string(std::streamsize length, std::streamoff offset, bool restore_position) {
	const auto pos = tell();
	seek_absolute(offset);

	auto result = read_string(length);

	if (restore_position) {
		seek_absolute(pos);
	}

	return result;
}

std::string BinaryReader::abs_offset_read_string(std::streamoff offset, bool restore_position) {
	const auto pos = tell();
	seek_absolute(offset);

	auto result = read_string();

	if (restore_position) {
		seek_absolute(pos);
	}

	return result;
}

std::string BinaryReader::rel_offset_read_string(std::streamsize length, std::streamoff offset, bool restore_position) {
	const auto pos = tell();
	seek_relative(offset);

	auto result = read_string(length);

	if (restore_position) {
		seek_absolute(pos);
	}

	return result;
}

std::string BinaryReader::rel_offset_read_string(std::streamoff offset, bool restore_position) {
	const auto pos = tell();
	seek_relative(offset);

	auto result = read_string();

	if (restore_position) {
		seek_absolute(pos);
	}

	return result;
}

void BinaryReader::seek_absolute(std::streamoff offset) {
	m_state &= ~std::ios_base::eofbit;
	if (fail()) {
		return;
	}

	if (offset < 0) {
		set_state(std::ios_base::failbit);
		return;
	}

	m_position = offset;
}

void BinaryReader::seek_relative(std::streamoff offset) {
	seek_absolute(m_position + offset);
}

std::streampos BinaryReader::tell() {
	return fail() ? std::streamoff{ -1 } : m_position;
}

size_t BinaryReader::size() const noexcept {
	return m_data.size();
}

std::ios_base::iostate BinaryReader::state() const noexcept {
	return m_state;
}

bool BinaryReader::good() const noexcept {
    return m_state == std::ios_base::goodbit;
}

bool BinaryReader::eof() const noexcept {
    return (m_state & std::ios_base::eofbit) != 0;
}

bool BinaryReader::fail() const noexcept {
    return (m_state & (std::ios_base::failbit | std::ios_base::badbit)) != 0;
}

bool BinaryReader::bad() const noexcept {
    return (m_state & std::ios_base::badbit) != 0;
}
