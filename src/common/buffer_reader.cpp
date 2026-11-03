#include "duckdb/common/buffer_reader.hpp"

#include "duckdb/common/exception.hpp"

namespace duckdb {

void BufferReader::ThrowForwardReadOutOfBounds() const {
	throw DataCorruptionException("Corrupted %s: attempted to read past the end of the segment", context);
}

void BufferReader::ThrowBackwardReadOutOfBounds() const {
	throw DataCorruptionException("Corrupted %s: attempted to read before the start of the segment", context);
}

void BufferReader::ThrowOffsetOutOfBounds() const {
	throw DataCorruptionException("Corrupted %s: offset is outside the segment", context);
}

void BufferReader::ThrowRangeOutOfBounds() const {
	throw DataCorruptionException("Corrupted %s: requested range extends past the end of the segment", context);
}

void BufferReader::ThrowArrayMisaligned() const {
	throw DataCorruptionException("Corrupted %s: array offset is misaligned", context);
}

void BufferReader::ThrowArrayOutOfBounds() const {
	throw DataCorruptionException("Corrupted %s: array count extends past the end of the segment", context);
}

void BufferReader::ThrowDestinationTooSmall() const {
	throw DataCorruptionException("Corrupted %s: read does not fit the destination buffer", context);
}

void BufferReader::Align(idx_t alignment) {
	if (alignment == 0) {
		throw InternalException("BufferReader::Align called with a zero alignment");
	}
	idx_t remainder = position % alignment;
	if (remainder == 0) {
		return;
	}
	Skip(alignment - remainder);
}

void BufferReader::AlignBackward(idx_t alignment) {
	if (alignment == 0) {
		throw InternalException("BufferReader::AlignBackward called with a zero alignment");
	}
	position -= position % alignment;
}

} // namespace duckdb
