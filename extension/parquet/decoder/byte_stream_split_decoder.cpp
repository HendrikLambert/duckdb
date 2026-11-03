#include "decoder/byte_stream_split_decoder.hpp"

#include <stdexcept>

#include "column_reader.hpp"
#include "parquet_reader.hpp"
#include "duckdb/common/helper.hpp"
#include "duckdb/common/numeric_utils.hpp"
#include "duckdb/common/shared_ptr_ipp.hpp"
#include "parquet_column_schema.hpp"
#include "parquet_types.h"
#include "duckdb/common/reusable_buffer.hpp"

namespace duckdb {
class Vector;

ByteStreamSplitDecoder::ByteStreamSplitDecoder(ColumnReader &reader)
    : reader(reader), decoded_data_buffer(reader.encoding_buffers[0]) {
}

static idx_t GetValueWidth(const ParquetColumnSchema &schema) {
	switch (schema.parquet_type) {
	case duckdb_parquet::Type::FLOAT:
	case duckdb_parquet::Type::INT32:
		return sizeof(int32_t);
	case duckdb_parquet::Type::DOUBLE:
	case duckdb_parquet::Type::INT64:
		return sizeof(int64_t);
	case duckdb_parquet::Type::FIXED_LEN_BYTE_ARRAY:
		return schema.type_length;
	default:
		throw std::runtime_error("BYTE_STREAM_SPLIT encoding is only supported for FLOAT, DOUBLE, INT32, INT64 or "
		                         "FIXED_LEN_BYTE_ARRAY data");
	}
}

void ByteStreamSplitDecoder::InitializePage() {
	auto &block = reader.block;
	// Subtract 1 from length as the block is allocated with 1 extra byte,
	// but the byte stream split encoder needs to know the correct data size.
	auto data = block.ReadBytes(block.Remaining());
	bss_decoder = make_uniq<BssDecoder>(data.data(), data.size() - 1, GetValueWidth(reader.Schema()));
}

void ByteStreamSplitDecoder::Read(uint8_t *defines, idx_t read_count, Vector &result, idx_t result_offset) {
	idx_t valid_count = reader.GetValidCount(defines, read_count, result_offset);
	auto &allocator = reader.reader.allocator;
	auto value_width = GetValueWidth(reader.Schema());

	if (reader.Schema().parquet_type == duckdb_parquet::Type::FIXED_LEN_BYTE_ARRAY) {
		// string readers can reference the decoded values, so the buffer must be able to outlive this call
		auto plain_data = make_shared_ptr<ReusableBuffer>();
		auto data = plain_data->Allocate(allocator, value_width * valid_count);
		bss_decoder->GetBatch(data.data(), NumericCast<uint32_t>(valid_count));
		BufferReader input(data, "Parquet decoded values");
		reader.Plain(input, plain_data, defines, read_count, result_offset, result);
		return;
	}

	auto data = decoded_data_buffer.Allocate(allocator, value_width * valid_count);
	bss_decoder->GetBatch(data.data(), NumericCast<uint32_t>(valid_count));
	BufferReader input(data, "Parquet decoded values");
	reader.Plain(input, defines, read_count, result_offset, result);
}

void ByteStreamSplitDecoder::Skip(uint8_t *defines, idx_t skip_count) {
	idx_t valid_count = reader.GetValidCount(defines, skip_count);
	bss_decoder->Skip(NumericCast<uint32_t>(valid_count));
}

} // namespace duckdb
