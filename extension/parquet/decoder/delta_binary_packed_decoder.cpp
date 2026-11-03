#include "decoder/delta_binary_packed_decoder.hpp"

#include <stdexcept>

#include "column_reader.hpp"
#include "parquet_reader.hpp"
#include "duckdb/common/helper.hpp"
#include "duckdb/common/shared_ptr_ipp.hpp"
#include "parquet_column_schema.hpp"
#include "parquet_types.h"
#include "duckdb/common/reusable_buffer.hpp"

namespace duckdb {
class Vector;

DeltaBinaryPackedDecoder::DeltaBinaryPackedDecoder(ColumnReader &reader)
    : reader(reader), decoded_data_buffer(reader.encoding_buffers[0]) {
}

void DeltaBinaryPackedDecoder::InitializePage() {
	auto &block = reader.block;
	auto data = block.ReadBytes(block.Remaining());
	dbp_decoder = make_uniq<DbpDecoder>(data.data(), data.size());
}

void DeltaBinaryPackedDecoder::Read(uint8_t *defines, idx_t read_count, Vector &result, idx_t result_offset) {
	idx_t valid_count = reader.GetValidCount(defines, read_count, result_offset);

	auto &allocator = reader.reader.allocator;
	unsafe_array_ptr<uint8_t> decoded_data(nullptr, 0);
	switch (reader.Schema().parquet_type) {
	case duckdb_parquet::Type::INT32:
		decoded_data = decoded_data_buffer.Allocate(allocator, sizeof(int32_t) * valid_count);
		dbp_decoder->GetBatch<int32_t>(decoded_data.data(), valid_count);
		break;
	case duckdb_parquet::Type::INT64:
		decoded_data = decoded_data_buffer.Allocate(allocator, sizeof(int64_t) * valid_count);
		dbp_decoder->GetBatch<int64_t>(decoded_data.data(), valid_count);
		break;

	default:
		throw std::runtime_error("DELTA_BINARY_PACKED should only be INT32 or INT64");
	}
	// Plain() will put NULLs in the right place
	BufferReader input(decoded_data, "Parquet decoded values");
	reader.Plain(input, defines, read_count, result_offset, result);
}

void DeltaBinaryPackedDecoder::Skip(uint8_t *defines, idx_t skip_count) {
	idx_t valid_count = reader.GetValidCount(defines, skip_count);
	switch (reader.Schema().parquet_type) {
	case duckdb_parquet::Type::INT32:
		dbp_decoder->Skip<int32_t>(valid_count);
		break;
	case duckdb_parquet::Type::INT64:
		dbp_decoder->Skip<int64_t>(valid_count);
		break;

	default:
		throw std::runtime_error("DELTA_BINARY_PACKED should only be INT32 or INT64");
	}
}

} // namespace duckdb
