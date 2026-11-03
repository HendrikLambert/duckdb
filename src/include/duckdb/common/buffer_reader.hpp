//===----------------------------------------------------------------------===//
//                         DuckDB
//
// duckdb/common/buffer_reader.hpp
//
//
//===----------------------------------------------------------------------===//

#pragma once

#include "duckdb/common/array_ptr.hpp"
#include "duckdb/common/helper.hpp"
#include "duckdb/common/likely.hpp"

#include <type_traits>

namespace duckdb {

//! A non-owning, bounds-checked reader over a fixed byte range.
//! The backing storage must remain valid while this reader or its views are in use.
class BufferReader {
public:
	BufferReader() : BufferReader(unsafe_array_ptr<const uint8_t>(nullptr, 0), "buffer") {
	}
	BufferReader(unsafe_array_ptr<const uint8_t> bytes, const char *context)
	    : bytes(bytes), position(0), context(context) {
	}
	BufferReader(const_data_ptr_t data, idx_t size, const char *context)
	    : BufferReader(unsafe_array_ptr<const uint8_t>(data, size), context) {
	}

public:
	idx_t Size() const {
		return bytes.size();
	}
	idx_t Position() const {
		return position;
	}
	idx_t Remaining() const {
		return Size() - position;
	}
	bool Finished() const {
		return position == Size();
	}
	bool CanRead(idx_t length) const {
		return length <= Remaining();
	}
	unsafe_array_ptr<const uint8_t> RemainingBytes() const {
		return unsafe_array_ptr<const uint8_t>(PointerAt(position), Remaining());
	}

	//! Loads one element at the current position and advances it.
	template <class T>
	T Read() {
		CheckForwardRead(sizeof(T));
		return UnsafeRead<T>();
	}

	//! The caller must validate the bytes before using unchecked reads or skips.
	template <class T>
	T UnsafeRead() {
		auto result = UnsafeGet<T>();
		position += sizeof(T);
		return result;
	}

	template <class T>
	T UnsafeGet() const {
		static_assert(std::is_trivially_copyable_v<T>, "Read element must be a trivially copyable data type");
		D_ASSERT(CanRead(sizeof(T)));
		return Load<T>(PointerAt(position));
	}

	void UnsafeSkip(idx_t length) {
		D_ASSERT(CanRead(length));
		position += length;
	}

	//! Loads one element before the current position and moves it backward.
	template <class T>
	T ReadBackward() {
		static_assert(std::is_trivially_copyable_v<T>, "ReadBackward element must be a trivially copyable data type");
		CheckBackwardRead(sizeof(T));
		position -= sizeof(T);
		return Load<T>(PointerAt(position));
	}

	//! Loads one element at offset without changing the position.
	template <class T>
	T Get(idx_t offset) const {
		static_assert(std::is_trivially_copyable_v<T>, "Get element must be a trivially copyable data type");
		CheckRange(offset, sizeof(T));
		return Load<T>(PointerAt(offset));
	}

	//! Returns a view over the next length bytes and advances the position.
	unsafe_array_ptr<const uint8_t> ReadBytes(idx_t length) {
		CheckForwardRead(length);
		unsafe_array_ptr<const uint8_t> result(PointerAt(position), length);
		position += length;
		return result;
	}

	//! Returns a view over the preceding length bytes and moves the position backward.
	unsafe_array_ptr<const uint8_t> ReadBytesBackward(idx_t length) {
		CheckBackwardRead(length);
		position -= length;
		return unsafe_array_ptr<const uint8_t>(PointerAt(position), length);
	}

	//! Returns a view over the next count aligned elements and advances the position.
	template <class T>
	unsafe_array_ptr<const T> ReadArray(idx_t count) {
		auto result = GetArray<T>(position, count);
		position += count * sizeof(T);
		return result;
	}

	//! Returns a view over the preceding count aligned elements and moves the position backward.
	template <class T>
	unsafe_array_ptr<const T> ReadArrayBackward(idx_t count) {
		if (DUCKDB_UNLIKELY(count > position / sizeof(T))) {
			ThrowBackwardReadOutOfBounds();
		}
		auto offset = position - count * sizeof(T);
		auto result = GetArray<T>(offset, count);
		position = offset;
		return result;
	}

	//! Copies the next length bytes into destination and advances the position.
	//! The caller must ensure destination has capacity for length bytes.
	void ReadBytesInto(data_ptr_t destination, idx_t length) {
		auto source = ReadBytes(length);
		if (length > 0) {
			memcpy(destination, source.data(), length);
		}
	}

	//! Copies the next length bytes into a fixed-size destination and advances the position.
	template <class T, idx_t N>
	void ReadBytesIntoArray(T (&destination)[N], idx_t length) {
		static_assert(std::is_trivially_copyable_v<T>,
		              "ReadBytesIntoArray element must be a trivially copyable data type");
		if (DUCKDB_UNLIKELY(length > sizeof(destination))) {
			ThrowDestinationTooSmall();
		}
		ReadBytesInto(data_ptr_cast(destination), length);
	}

	//! Copies the next count elements into a fixed-size destination and advances the position.
	template <class T, idx_t N>
	void ReadIntoArray(T (&destination)[N], idx_t count) {
		static_assert(std::is_trivially_copyable_v<T>, "ReadIntoArray element must be a trivially copyable data type");
		if (DUCKDB_UNLIKELY(count > N)) {
			ThrowDestinationTooSmall();
		}
		ReadBytesInto(data_ptr_cast(destination), count * sizeof(T));
	}

	//! Returns a view over the next length bytes aligned for T and advances the position.
	template <class T>
	unsafe_array_ptr<const uint8_t> ReadBytesAligned(idx_t length) {
		CheckForwardRead(length);
		CheckAlignment<T>(position);
		return ReadBytes(length);
	}

	//! Returns a view over length bytes at offset without changing the position.
	unsafe_array_ptr<const uint8_t> GetBytes(idx_t offset, idx_t length) const {
		CheckRange(offset, length);
		return unsafe_array_ptr<const uint8_t>(PointerAt(offset), length);
	}

	//! Checks alignment at a byte offset, without validating its range or moving the position.
	template <class T>
	void CheckAlignment(idx_t offset) const {
		// Use integer arithmetic to avoid forming a pointer outside the buffer.
		if (DUCKDB_UNLIKELY((reinterpret_cast<uintptr_t>(bytes.data()) + offset) % alignof(T) != 0)) { // NOLINT
			ThrowArrayMisaligned();
		}
	}

	//! Validates that count aligned elements fit at byte offset.
	template <class T>
	void CheckArray(idx_t offset, idx_t count) const {
		static_assert(std::is_trivially_copyable_v<T>, "CheckArray element must be a trivially copyable data type");
		CheckRange(offset, 0);
		CheckAlignment<T>(offset);
		// Use division so an untrusted count cannot lead to overflow.
		if (DUCKDB_UNLIKELY(count > (Size() - offset) / sizeof(T))) {
			ThrowArrayOutOfBounds();
		}
	}

	//! Returns a view over count elements at byte offset.
	template <class T>
	unsafe_array_ptr<const T> GetArray(idx_t offset, idx_t count) const {
		return GetArraySlice<T>(offset, 0, count);
	}

	//! Returns a view over elements [start, start + count) in the array at byte offset.
	template <class T>
	unsafe_array_ptr<const T> GetArraySlice(idx_t offset, idx_t start, idx_t count) const {
		CheckArray<T>(offset, start);
		auto capacity = (Size() - offset) / sizeof(T);
		if (DUCKDB_UNLIKELY(count > capacity - start)) {
			ThrowArrayOutOfBounds();
		}
		return unsafe_array_ptr<const T>(reinterpret_cast<const T *>(PointerAt(offset + start * sizeof(T))),
		                                 count); // NOLINT
	}

	//! Loads the element at index after validating array_count elements at byte offset.
	template <class T>
	T GetArrayElement(idx_t offset, idx_t array_count, idx_t index) const {
		CheckArray<T>(offset, array_count);
		if (DUCKDB_UNLIKELY(index >= array_count)) {
			ThrowArrayOutOfBounds();
		}
		return Load<T>(PointerAt(offset + index * sizeof(T)));
	}

	//! Returns a reader over the next length bytes and advances this reader's position.
	BufferReader ReadSubReader(idx_t length, const char *sub_context) {
		return BufferReader(ReadBytes(length), sub_context);
	}

	//! Returns a reader over [offset, offset + length) without advancing this reader's position.
	BufferReader GetSubReader(idx_t offset, idx_t length, const char *sub_context) const {
		return BufferReader(GetBytes(offset, length), sub_context);
	}

	//! Returns a reader over count elements at byte offset.
	template <class T>
	BufferReader GetArraySubReader(idx_t offset, idx_t count, const char *sub_context) const {
		CheckArray<T>(offset, count);
		return GetSubReader(offset, count * sizeof(T), sub_context);
	}

	void Skip(idx_t length) {
		CheckForwardRead(length);
		position += length;
	}

	void SetPosition(idx_t new_position) {
		CheckRange(new_position, 0);
		position = new_position;
	}

	//! Aligns the position relative to this reader's origin.
	//! Throws if alignment is zero or the padding exceeds the range.
	DUCKDB_API void Align(idx_t alignment);

	//! Aligns the position backward relative to this reader's origin.
	//! Throws if alignment is zero.
	DUCKDB_API void AlignBackward(idx_t alignment);

	void CheckForwardRead(idx_t length) const {
		if (DUCKDB_UNLIKELY(!CanRead(length))) {
			ThrowForwardReadOutOfBounds();
		}
	}

	void CheckBackwardRead(idx_t length) const {
		if (DUCKDB_UNLIKELY(length > position)) {
			ThrowBackwardReadOutOfBounds();
		}
	}

	void CheckRange(idx_t offset, idx_t length) const {
		if (DUCKDB_UNLIKELY(offset > Size())) {
			ThrowOffsetOutOfBounds();
		}
		if (DUCKDB_UNLIKELY(length > Size() - offset)) {
			ThrowRangeOutOfBounds();
		}
	}

private:
	const_data_ptr_t PointerAt(idx_t offset) const {
		// Empty readers may have no allocation.
		return offset == 0 ? bytes.data() : bytes.data() + offset;
	}

	//! Keep exception construction out of bounds-checking paths.
	[[noreturn]] DUCKDB_API void ThrowForwardReadOutOfBounds() const;
	[[noreturn]] DUCKDB_API void ThrowBackwardReadOutOfBounds() const;
	[[noreturn]] DUCKDB_API void ThrowOffsetOutOfBounds() const;
	[[noreturn]] DUCKDB_API void ThrowRangeOutOfBounds() const;
	[[noreturn]] DUCKDB_API void ThrowArrayMisaligned() const;
	[[noreturn]] DUCKDB_API void ThrowArrayOutOfBounds() const;
	[[noreturn]] DUCKDB_API void ThrowDestinationTooSmall() const;

private:
	unsafe_array_ptr<const uint8_t> bytes;
	idx_t position;
	//! Short region label used in corruption exception messages.
	const char *context;
};

} // namespace duckdb
