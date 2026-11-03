#include "duckdb/storage/compression/compression_segment_reader.hpp"

#include "duckdb/common/exception.hpp"
#include "duckdb/storage/buffer/buffer_handle.hpp"
#include "duckdb/storage/table/column_segment.hpp"

namespace duckdb {

CompressionSegmentReader CreateCompressionSegmentReader(const BufferHandle &handle, const ColumnSegment &segment,
                                                        const char *context) {
	auto block_offset = segment.GetBlockOffset();
	auto block_size = segment.GetBlockSize();
	if (DUCKDB_UNLIKELY(block_offset > block_size)) {
		throw DataCorruptionException("Corrupted %s: block offset exceeds the block size", context);
	}
	auto reader_size = block_size - block_offset;
	auto &data_size = segment.GetDataSize();
	if (data_size) {
		if (DUCKDB_UNLIKELY(*data_size > reader_size)) {
			throw DataCorruptionException("Corrupted %s: segment byte size exceeds the remaining block size", context);
		}
		reader_size = *data_size;
	}
	return CompressionSegmentReader(handle.Ptr() + block_offset, reader_size, context);
}

} // namespace duckdb
