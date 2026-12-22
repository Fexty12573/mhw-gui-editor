#pragma once

#include <cstring>
#include <filesystem>
#include <ios>
#include <string>
#include <span>
#include <vector>

// Reads the whole file into memory first, the formats are read with a lot of jumps between tables. Like with a stream, everything after
// a failed read fails too, the values are 0 then.
class BinaryReader {
public:
	explicit BinaryReader(const std::string& path);
    explicit BinaryReader(const std::filesystem::path& path);

	// ----------------------------------
	// Methods for reading data
	// ----------------------------------

	template<typename T>
	[[nodiscard]] T read() {
		T value{};
		read_raw(&value, sizeof(T));
		return value;
	}

	template<typename T>
	[[nodiscard]] T read_skip(std::streamoff skip_after) {
		T v = read<T>();
		seek_relative(skip_after);
		return v;
	} 

	[[nodiscard]] std::string read_string(std::streamsize length);
	[[nodiscard]] std::string read_string();
	void read_bytes(std::span<uint8_t> buffer);

	// ----------------------------------
	// Methods for reading at an offset
	// ----------------------------------

	template<class T> [[nodiscard]] T abs_offset_read(std::streamoff offset, bool restore_position = true) {
		const auto pos = tell();
		seek_absolute(offset);

		T v = read<T>();

		if (restore_position) {
			seek_absolute(pos);
		}

		return v;
	}
	template<class T> [[nodiscard]] T rel_offset_read(std::streamoff offset, bool restore_position = true) {
		const auto pos = tell();
		seek_relative(offset);

		T v = read<T>();

		if (restore_position) {
			seek_absolute(pos);
		}

		return v;
	}

	[[nodiscard]] std::string abs_offset_read_string(std::streamsize length, std::streamoff offset, bool restore_position = true);
	[[nodiscard]] std::string abs_offset_read_string(std::streamoff offset, bool restore_position = true);
	[[nodiscard]] std::string rel_offset_read_string(std::streamsize length, std::streamoff offset, bool restore_position = true);
	[[nodiscard]] std::string rel_offset_read_string(std::streamoff offset, bool restore_position = true);

	// ----------------------------------
	// General methods
	// ----------------------------------

	void seek_absolute(std::streamoff offset);
	void seek_relative(std::streamoff offset);

	[[nodiscard]] std::streampos tell();
	[[nodiscard]] size_t size() const noexcept;

	[[nodiscard]] std::ios_base::iostate state() const noexcept;
    [[nodiscard]] bool good() const noexcept;
    [[nodiscard]] bool eof() const noexcept;
    [[nodiscard]] bool fail() const noexcept;
    [[nodiscard]] bool bad() const noexcept;

private:
	void read_raw(void* out, size_t size);
	void set_state(std::ios_base::iostate state);

	std::vector<char> m_data;
	std::streamoff m_position = 0;
	std::ios_base::iostate m_state = std::ios_base::goodbit;
};

