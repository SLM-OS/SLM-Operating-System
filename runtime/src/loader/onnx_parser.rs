//! ONNX model parser.
//!
//! Interprets protobuf wire data according to the ONNX schema (onnx.proto3).
//! Field numbers are hardcoded from the spec.
//!
//! The parser produces a `ParsedOnnx` struct that borrows weight data from
//! the input buffer (zero-copy for raw_data fields). The `build_graph` function
//! converts the borrowed parse result into an owned `OperatorGraph`.
//!
//! # Stack Usage
//!
//! `ParsedOnnx` is carefully sized to fit within a 32KB kernel task stack
//! alongside the call chain. Total struct size is ~6KB with current constants.

use super::protobuf::{self, ProtoIter, ParseError, FieldData};
use super::graph::*;
use crate::loader::error::LoadError;

// =============================================================================
// ONNX protobuf field numbers (from onnx.proto3)
// =============================================================================

// ModelProto
const MODEL_IR_VERSION: u32 = 1;
const MODEL_GRAPH: u32 = 7;

// GraphProto
const GRAPH_NODE: u32 = 1;
const GRAPH_NAME: u32 = 2;
const GRAPH_INITIALIZER: u32 = 5;
const GRAPH_INPUT: u32 = 11;
const GRAPH_OUTPUT: u32 = 12;

// NodeProto
const NODE_INPUT: u32 = 1;
const NODE_OUTPUT: u32 = 2;
const NODE_NAME: u32 = 3;
const NODE_OP_TYPE: u32 = 4;
const NODE_ATTRIBUTE: u32 = 5;

// AttributeProto field numbers
const ATTR_NAME: u32 = 1;
const ATTR_I: u32 = 3;
const ATTR_S: u32 = 4;
const ATTR_INTS: u32 = 8;

// TensorProto
const TENSOR_DIMS: u32 = 1;
const TENSOR_DATA_TYPE: u32 = 2;
const TENSOR_FLOAT_DATA: u32 = 4;
const TENSOR_INT64_DATA: u32 = 7;
const TENSOR_NAME: u32 = 8;
const TENSOR_RAW_DATA: u32 = 9;
const TENSOR_EXTERNAL_DATA: u32 = 13;
const TENSOR_DATA_LOCATION: u32 = 14;

/// `TensorProto.DataLocation.EXTERNAL`
const DATA_LOCATION_EXTERNAL: u64 = 1;

// ValueInfoProto
const VALUE_INFO_NAME: u32 = 1;
const VALUE_INFO_TYPE: u32 = 2;

// TypeProto
const TYPE_TENSOR_TYPE: u32 = 1;

// TypeProto.Tensor
const TENSOR_TYPE_ELEM_TYPE: u32 = 1;
const TENSOR_TYPE_SHAPE: u32 = 2;

// TensorShapeProto
const SHAPE_DIM: u32 = 1;

// TensorShapeProto.Dimension
const DIM_VALUE: u32 = 1;

// =============================================================================
// Parser constants — kept small to fit in 16KB stack
// =============================================================================

/// Maximum nodes in a parsed graph.
pub const MAX_NODES: usize = 16;

/// Maximum weight tensors (initializers).
pub const MAX_INITIALIZERS: usize = 16;

/// Maximum graph-level inputs/outputs.
pub const MAX_IO: usize = 4;

/// Maximum inputs per node.
pub const MAX_NODE_INPUTS_PARSE: usize = 3;

/// Maximum outputs per node.
pub const MAX_NODE_OUTPUTS_PARSE: usize = 2;

/// Name buffer length — must accommodate ONNX tensor names.
/// MNIST-12 has names up to 38 chars (e.g., "Pooling160_Output_0_reshape0_shape").
pub const NAME_LEN: usize = 40;

// =============================================================================
// Parser types
// =============================================================================

/// Fixed-size name for parser intermediates (24 bytes + length).
#[derive(Clone, Copy)]
pub struct Name {
    pub bytes: [u8; NAME_LEN],
    pub len: u8,
}

impl Name {
    pub const EMPTY: Self = Self {
        bytes: [0; NAME_LEN],
        len: 0,
    };

    pub fn from_bytes(src: &[u8]) -> Self {
        let mut name = Self::EMPTY;
        let copy_len = if src.len() < NAME_LEN { src.len() } else { NAME_LEN - 1 };
        name.bytes[..copy_len].copy_from_slice(&src[..copy_len]);
        // Explicitly NUL-terminate the byte after the copy. Today this
        // is redundant because `EMPTY` zero-fills `bytes`, but if a
        // future change ever shortens `EMPTY` or reuses an existing
        // `Name` instance the trailing byte could carry stale data
        // through C string conversions. NAME_LEN > 0 is statically
        // implied by `bytes: [u8; NAME_LEN]`.
        if copy_len < NAME_LEN {
            name.bytes[copy_len] = 0;
        }
        name.len = copy_len as u8;
        name
    }

    pub fn as_bytes(&self) -> &[u8] {
        &self.bytes[..self.len as usize]
    }

    pub fn is_empty(&self) -> bool {
        self.len == 0
    }
}

impl core::fmt::Debug for Name {
    fn fmt(&self, f: &mut core::fmt::Formatter<'_>) -> core::fmt::Result {
        let s = core::str::from_utf8(self.as_bytes()).unwrap_or("<invalid>");
        write!(f, "\"{}\"", s)
    }
}

/// ONNX data type (parsed from TensorProto.data_type).
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
#[repr(u8)]
pub enum OnnxDataType {
    Float = 1,
    UInt8 = 2,
    Int8 = 3,
    Int32 = 6,
    Int64 = 7,
    Float16 = 10,
    Unknown = 0,
}

impl OnnxDataType {
    pub fn from_u32(v: u32) -> Self {
        match v {
            1 => OnnxDataType::Float,
            2 => OnnxDataType::UInt8,
            3 => OnnxDataType::Int8,
            6 => OnnxDataType::Int32,
            7 => OnnxDataType::Int64,
            10 => OnnxDataType::Float16,
            _ => OnnxDataType::Unknown,
        }
    }

    /// Size of one element in bytes.
    pub fn element_size(&self) -> usize {
        match self {
            OnnxDataType::Float | OnnxDataType::Int32 => 4,
            OnnxDataType::Int64 => 8,
            OnnxDataType::UInt8 | OnnxDataType::Int8 => 1,
            OnnxDataType::Float16 => 2,
            OnnxDataType::Unknown => 0,
        }
    }
}

/// Parsed tensor shape.
#[derive(Debug, Clone, Copy)]
pub struct ParsedShape {
    pub dims: [i64; MAX_DIMS],
    pub ndim: u8,
}

impl ParsedShape {
    pub const EMPTY: Self = Self {
        dims: [0; MAX_DIMS],
        ndim: 0,
    };

    /// Number of elements (1 for a scalar, which has no dimensions). None if a
    /// dimension is negative or does not fit u32, or if the product overflows.
    pub fn checked_num_elements(&self) -> Option<usize> {
        self.dims[..self.ndim as usize].iter().try_fold(1usize, |n, &d| {
            n.checked_mul(u32::try_from(d).ok()? as usize)
        })
    }
}

/// A weight tensor (initializer) with zero-copy reference to data.
/// Size: ~50 bytes (Name=25 + Shape=65 + dt=1 + 2×16 ptrs ≈ 123 bytes)
#[derive(Clone, Copy)]
pub struct TensorInfo<'a> {
    pub name: Name,
    pub shape: ParsedShape,
    pub data_type: OnnxDataType,
    /// Raw weight data (field 9: raw_data). Points into the ONNX buffer.
    pub raw_data: Option<&'a [u8]>,
    /// Packed float data (field 4: float_data). Points into the ONNX buffer.
    pub float_data: Option<&'a [u8]>,
    /// Packed int64 data (field 7: int64_data). Points into the ONNX buffer.
    pub int64_data: Option<&'a [u8]>,
}

impl<'a> TensorInfo<'a> {
    pub const EMPTY: Self = Self {
        name: Name::EMPTY,
        shape: ParsedShape::EMPTY,
        data_type: OnnxDataType::Unknown,
        raw_data: None,
        float_data: None,
        int64_data: None,
    };

    /// Total number of elements. `parse_onnx` refuses a shape without a count,
    /// so the 0 is never returned for a parsed tensor.
    pub fn num_elements(&self) -> usize {
        self.shape.checked_num_elements().unwrap_or(0)
    }

    /// Whether the data in the file is exactly what the shape and type declare
    /// (#1700). The engine reads as many elements as the shape says.
    ///
    /// True for a tensor without data and for a type of unknown size: the
    /// loader hands neither to the engine.
    pub fn data_matches_shape(&self) -> bool {
        let bytes = if let Some(raw) = self.raw_data {
            Some(raw.len())
        } else if let Some(floats) = self.float_data {
            Some(floats.len())
        } else if let Some(list) = self.int64_data {
            // Varints here, eight bytes each once decoded.
            protobuf::packed_varint_i64(list)
                .try_fold(0usize, |n, v| v.ok().and_then(|_| n.checked_add(8)))
        } else {
            return true;
        };
        match (bytes, self.data_type.element_size()) {
            (None, _) => false,
            (Some(_), 0) => true,
            (Some(bytes), size) => self.num_elements().checked_mul(size) == Some(bytes),
        }
    }

    /// Total weight data size in bytes.
    pub fn data_size(&self) -> usize {
        if let Some(raw) = self.raw_data {
            return raw.len();
        }
        if let Some(floats) = self.float_data {
            return floats.len();
        }
        if let Some(i64s) = self.int64_data {
            return i64s.len();
        }
        // saturating_mul: a huge shape without data gives `usize::MAX`
        // rather than wrapping.
        self.num_elements().saturating_mul(self.data_type.element_size())
    }
}

/// A parsed node in the ONNX graph.
/// Size: ~195 bytes (Name×5 + 2 counts = 25*5 + 2 ≈ 127)
/// Actually: 25(op) + 25(name) + 25*3(in) + 1(cnt) + 25*2(out) + 1(cnt) = 177 bytes
#[derive(Clone, Copy)]
pub struct ParsedNode {
    pub op_type: Name,
    pub name: Name,
    pub inputs: [Name; MAX_NODE_INPUTS_PARSE],
    pub input_count: u8,
    pub outputs: [Name; MAX_NODE_OUTPUTS_PARSE],
    pub output_count: u8,
    /// Conv / pooling attributes (#1086); EMPTY when the node has none.
    pub attrs: NodeAttrs,
}

impl ParsedNode {
    pub const EMPTY: Self = Self {
        op_type: Name::EMPTY,
        name: Name::EMPTY,
        inputs: [Name::EMPTY; MAX_NODE_INPUTS_PARSE],
        input_count: 0,
        outputs: [Name::EMPTY; MAX_NODE_OUTPUTS_PARSE],
        output_count: 0,
        attrs: NodeAttrs::EMPTY,
    };
}

/// A graph input or output specification.
#[derive(Clone, Copy)]
pub struct ValueInfo {
    pub name: Name,
    pub shape: ParsedShape,
    pub elem_type: OnnxDataType,
}

impl ValueInfo {
    pub const EMPTY: Self = Self {
        name: Name::EMPTY,
        shape: ParsedShape::EMPTY,
        elem_type: OnnxDataType::Unknown,
    };
}

/// Complete parsed ONNX model.
///
/// Lifetime `'a` borrows from the input ONNX data buffer (for weight data).
///
/// Stack size: ~6KB total
///   ParsedNode × 16 = ~2,832
///   TensorInfo × 16 = ~1,968
///   ValueInfo × 4 × 2 = ~768
///   Overhead = ~100
///   Total ≈ 5,668 bytes
pub struct ParsedOnnx<'a> {
    pub ir_version: i64,
    pub graph_name: Name,
    pub nodes: [ParsedNode; MAX_NODES],
    pub node_count: usize,
    pub initializers: [TensorInfo<'a>; MAX_INITIALIZERS],
    pub initializer_count: usize,
    pub inputs: [ValueInfo; MAX_IO],
    pub input_count: usize,
    pub outputs: [ValueInfo; MAX_IO],
    pub output_count: usize,
}

impl<'a> ParsedOnnx<'a> {
    pub fn new() -> Self {
        Self {
            ir_version: 0,
            graph_name: Name::EMPTY,
            nodes: [ParsedNode::EMPTY; MAX_NODES],
            node_count: 0,
            initializers: [TensorInfo::EMPTY; MAX_INITIALIZERS],
            initializer_count: 0,
            inputs: [ValueInfo::EMPTY; MAX_IO],
            input_count: 0,
            outputs: [ValueInfo::EMPTY; MAX_IO],
            output_count: 0,
        }
    }

    /// Total weight data size across all initializers.
    pub fn total_weight_size(&self) -> usize {
        let mut total = 0usize;
        for i in 0..self.initializer_count {
            total = total.saturating_add(self.initializers[i].data_size());
        }
        total
    }

    /// Total weight size after FP16→FP32 expansion.
    ///
    /// FP16 tensors are converted to FP32 at load time, so they need
    /// twice the storage of their on-disk representation.
    ///
    /// Int64 tensors that come in via the protobuf `int64_data` field
    /// are stored as varints on disk (1-10 bytes each) but decoded to
    /// raw little-endian 8-byte values at load time. Budget the
    /// decoded size (num_elements * 8) so the loader's per-tensor
    /// bounds check sees a budget that matches the actual write.
    pub fn total_weight_size_expanded(&self) -> usize {
        let mut total = 0usize;
        for i in 0..self.initializer_count {
            let t = &self.initializers[i];
            if t.data_type == OnnxDataType::Float16 {
                // FP16 weights will be expanded to FP32 (2 bytes → 4 bytes)
                total = total.saturating_add(t.num_elements().saturating_mul(4));
            } else if t.data_type == OnnxDataType::Int64 && t.int64_data.is_some() {
                // Varint-packed int64 expands to 8 bytes per element.
                total = total.saturating_add(t.num_elements().saturating_mul(8));
            } else {
                total = total.saturating_add(t.data_size());
            }
        }
        total
    }
}

// =============================================================================
// Parsing functions
// =============================================================================

/// Parse an ONNX model from a protobuf-encoded buffer.
///
/// The returned `ParsedOnnx` borrows weight data from `data`.
/// Struct is ~6KB — fits in the 32KB kernel task stack.
pub fn parse_onnx(data: &[u8]) -> Result<ParsedOnnx<'_>, ParseError> {
    let mut model = ParsedOnnx::new();

    // Iterate ModelProto fields
    for field in ProtoIter::new(data) {
        let field = field?;
        match field.field_number {
            MODEL_IR_VERSION => {
                model.ir_version = protobuf::field_as_i64(&field);
            }
            MODEL_GRAPH => {
                if let FieldData::Bytes(graph_data) = field.data {
                    parse_graph(graph_data, &mut model)?;
                }
            }
            _ => {} // Skip opset_import and other fields
        }
    }

    Ok(model)
}

/// Parse a GraphProto message.
fn parse_graph<'a>(data: &'a [u8], model: &mut ParsedOnnx<'a>) -> Result<(), ParseError> {
    for field in ProtoIter::new(data) {
        let field = field?;
        match field.field_number {
            GRAPH_NAME => {
                if let Some(name) = protobuf::field_as_str(&field) {
                    model.graph_name = Name::from_bytes(name);
                }
            }
            GRAPH_NODE => {
                if let FieldData::Bytes(node_data) = field.data {
                    if model.node_count < MAX_NODES {
                        model.nodes[model.node_count] = parse_node(node_data)?;
                        model.node_count += 1;
                    }
                }
            }
            GRAPH_INITIALIZER => {
                if let FieldData::Bytes(tensor_data) = field.data {
                    if model.initializer_count < MAX_INITIALIZERS {
                        model.initializers[model.initializer_count] =
                            parse_tensor_proto(tensor_data)?;
                        model.initializer_count += 1;
                    }
                }
            }
            GRAPH_INPUT => {
                if let FieldData::Bytes(vi_data) = field.data {
                    if model.input_count < MAX_IO {
                        model.inputs[model.input_count] = parse_value_info(vi_data)?;
                        model.input_count += 1;
                    }
                }
            }
            GRAPH_OUTPUT => {
                if let FieldData::Bytes(vi_data) = field.data {
                    if model.output_count < MAX_IO {
                        model.outputs[model.output_count] = parse_value_info(vi_data)?;
                        model.output_count += 1;
                    }
                }
            }
            _ => {}
        }
    }
    Ok(())
}

/// Parse a NodeProto message.
fn parse_node(data: &[u8]) -> Result<ParsedNode, ParseError> {
    let mut node = ParsedNode::EMPTY;

    for field in ProtoIter::new(data) {
        let field = field?;
        match field.field_number {
            NODE_INPUT => {
                if let Some(name) = protobuf::field_as_str(&field) {
                    if (node.input_count as usize) < MAX_NODE_INPUTS_PARSE {
                        node.inputs[node.input_count as usize] = Name::from_bytes(name);
                        node.input_count += 1;
                    }
                }
            }
            NODE_OUTPUT => {
                if let Some(name) = protobuf::field_as_str(&field) {
                    if (node.output_count as usize) < MAX_NODE_OUTPUTS_PARSE {
                        node.outputs[node.output_count as usize] = Name::from_bytes(name);
                        node.output_count += 1;
                    }
                }
            }
            NODE_NAME => {
                if let Some(name) = protobuf::field_as_str(&field) {
                    node.name = Name::from_bytes(name);
                }
            }
            NODE_OP_TYPE => {
                if let Some(name) = protobuf::field_as_str(&field) {
                    node.op_type = Name::from_bytes(name);
                }
            }
            NODE_ATTRIBUTE => {
                if let FieldData::Bytes(attr) = field.data {
                    parse_attribute(attr, &mut node.attrs)?;
                }
            }
            _ => {} // Skip domain, doc_string, etc.
        }
    }

    Ok(node)
}

/// Collect INTS values from an AttributeProto `ints` field (packed, or
/// one varint per field) into `out`, counting every value in `n` (so
/// `n > out.len()` means there were too many). Values outside
/// 0..=u16::MAX mark the attribute unsupported.
fn collect_ints(field: &protobuf::ProtoField, out: &mut [u16], n: &mut usize,
                unsupported: &mut bool) -> Result<(), ParseError> {
    let mut push = |v: i64, n: &mut usize| {
        if *n < out.len() {
            if (0..=u16::MAX as i64).contains(&v) {
                out[*n] = v as u16;
            } else {
                *unsupported = true;
            }
        }
        *n += 1;
    };
    match field.data {
        FieldData::Varint(v) => push(v as i64, n),
        FieldData::Bytes(b) => {
            for v in protobuf::packed_varint_i64(b) {
                push(v?, n);
            }
        }
        _ => {}
    }
    Ok(())
}

/// Parse one AttributeProto into the 2-D Conv / pooling attributes the
/// CPU ops use (kernel_shape, strides, pads, dilations, group, auto_pad,
/// ceil_mode). Other attributes are ignored. A value the ops cannot
/// represent sets `attrs.unsupported`, so the engine refuses the node
/// rather than silently running it with defaults (#1086: Conv padding
/// and the MaxPool kernel used to be hard-coded).
fn parse_attribute(data: &[u8], attrs: &mut NodeAttrs) -> Result<(), ParseError> {
    let mut name: &[u8] = &[];
    // First pass: the name (field order is not guaranteed).
    for field in ProtoIter::new(data) {
        let field = field?;
        if field.field_number == ATTR_NAME {
            if let Some(n) = protobuf::field_as_str(&field) {
                name = n;
            }
        }
    }

    let mut ints = [0u16; 4];
    let mut n_ints = 0usize;
    let mut int_val: Option<i64> = None;
    let mut str_val: &[u8] = &[];
    let mut unsupported = false;
    for field in ProtoIter::new(data) {
        let field = field?;
        match field.field_number {
            ATTR_INTS => collect_ints(&field, &mut ints, &mut n_ints, &mut unsupported)?,
            ATTR_I => int_val = Some(protobuf::field_as_i64(&field)),
            ATTR_S => str_val = protobuf::field_as_str(&field).unwrap_or(&[]),
            _ => {}
        }
    }

    match name {
        b"kernel_shape" => {
            attrs.has_kernel_shape = true;
            if n_ints == 2 { attrs.kernel_shape = [ints[0], ints[1]]; } else { unsupported = true; }
        }
        b"strides" => {
            attrs.has_strides = true;
            if n_ints == 2 { attrs.strides = [ints[0], ints[1]]; } else { unsupported = true; }
        }
        b"dilations" => {
            if n_ints == 2 { attrs.dilations = [ints[0], ints[1]]; } else { unsupported = true; }
        }
        b"pads" => {
            if n_ints == 4 { attrs.pads = ints; } else { unsupported = true; }
        }
        b"group" => match int_val {
            Some(g) if (1..=u16::MAX as i64).contains(&g) => attrs.group = g as u16,
            _ => unsupported = true,
        },
        b"auto_pad" => {
            attrs.auto_pad = match str_val {
                b"NOTSET" | b"" => AutoPad::NotSet,
                b"SAME_UPPER" => AutoPad::SameUpper,
                b"SAME_LOWER" => AutoPad::SameLower,
                b"VALID" => AutoPad::Valid,
                _ => { unsupported = true; AutoPad::NotSet }
            };
        }
        b"ceil_mode" => {
            if int_val.unwrap_or(0) != 0 { unsupported = true; }
        }
        _ => {}
    }
    if unsupported {
        attrs.unsupported = true;
    }
    Ok(())
}

/// Parse a TensorProto message (initializer / weight tensor).
fn parse_tensor_proto<'a>(data: &'a [u8]) -> Result<TensorInfo<'a>, ParseError> {
    let mut tensor = TensorInfo::EMPTY;
    let mut has_external_data = false;
    let mut is_external = false;

    for field in ProtoIter::new(data) {
        let field = field?;
        match field.field_number {
            TENSOR_DIMS => {
                match field.data {
                    FieldData::Bytes(packed) => {
                        for val in protobuf::packed_varint_i64(packed) {
                            push_dim(&mut tensor.shape, val?)?;
                        }
                    }
                    FieldData::Varint(v) => push_dim(&mut tensor.shape, v as i64)?,
                    _ => {}
                }
            }
            TENSOR_DATA_TYPE => {
                let dt = protobuf::field_as_u64(&field) as u32;
                tensor.data_type = OnnxDataType::from_u32(dt);
            }
            TENSOR_FLOAT_DATA => {
                if let FieldData::Bytes(packed) = field.data {
                    tensor.float_data = Some(packed);
                }
            }
            TENSOR_INT64_DATA => {
                if let FieldData::Bytes(packed) = field.data {
                    tensor.int64_data = Some(packed);
                }
            }
            TENSOR_NAME => {
                if let Some(name) = protobuf::field_as_str(&field) {
                    tensor.name = Name::from_bytes(name);
                }
            }
            TENSOR_RAW_DATA => {
                if let FieldData::Bytes(raw) = field.data {
                    tensor.raw_data = Some(raw);
                }
            }
            TENSOR_EXTERNAL_DATA => has_external_data = true,
            TENSOR_DATA_LOCATION => {
                is_external = protobuf::field_as_u64(&field) == DATA_LOCATION_EXTERNAL;
            }
            _ => {}
        }
    }

    // ONNX allows one of the fields. Where a file has more, an empty one does
    // not count, and the typed ones go first: they were read before `raw_data`
    // was (#1726).
    let filled = |d: Option<&[u8]>| d.is_some_and(|d| !d.is_empty());
    if filled(tensor.float_data) || filled(tensor.int64_data) {
        tensor.raw_data = None;
    } else if filled(tensor.raw_data) {
        tensor.float_data = None;
        tensor.int64_data = None;
    } else if has_external_data {
        is_external = true;
    }
    if is_external {
        return Err(ParseError::ExternalData);
    }

    // Also refuses negative dimensions and those that do not fit u32.
    tensor.shape.checked_num_elements().ok_or(ParseError::InvalidShape)?;
    Ok(tensor)
}

/// Append an initializer dimension. One too many is an error: without it the
/// shape would describe a smaller tensor.
fn push_dim(shape: &mut ParsedShape, dim: i64) -> Result<(), ParseError> {
    let slot = shape.dims.get_mut(shape.ndim as usize).ok_or(ParseError::InvalidShape)?;
    *slot = dim;
    shape.ndim += 1;
    Ok(())
}

/// Parse a ValueInfoProto message (graph input/output).
fn parse_value_info(data: &[u8]) -> Result<ValueInfo, ParseError> {
    let mut vi = ValueInfo::EMPTY;

    for field in ProtoIter::new(data) {
        let field = field?;
        match field.field_number {
            VALUE_INFO_NAME => {
                if let Some(name) = protobuf::field_as_str(&field) {
                    vi.name = Name::from_bytes(name);
                }
            }
            VALUE_INFO_TYPE => {
                if let FieldData::Bytes(type_data) = field.data {
                    parse_type_proto(type_data, &mut vi)?;
                }
            }
            _ => {}
        }
    }

    Ok(vi)
}

/// Parse a TypeProto message.
fn parse_type_proto(data: &[u8], vi: &mut ValueInfo) -> Result<(), ParseError> {
    for field in ProtoIter::new(data) {
        let field = field?;
        if field.field_number == TYPE_TENSOR_TYPE {
            if let FieldData::Bytes(tensor_type_data) = field.data {
                parse_tensor_type(tensor_type_data, vi)?;
            }
        }
    }
    Ok(())
}

/// Parse a TypeProto.Tensor message.
fn parse_tensor_type(data: &[u8], vi: &mut ValueInfo) -> Result<(), ParseError> {
    for field in ProtoIter::new(data) {
        let field = field?;
        match field.field_number {
            TENSOR_TYPE_ELEM_TYPE => {
                let et = protobuf::field_as_u64(&field) as u32;
                vi.elem_type = OnnxDataType::from_u32(et);
            }
            TENSOR_TYPE_SHAPE => {
                if let FieldData::Bytes(shape_data) = field.data {
                    parse_tensor_shape(shape_data, &mut vi.shape)?;
                }
            }
            _ => {}
        }
    }
    Ok(())
}

/// Parse a TensorShapeProto message.
fn parse_tensor_shape(data: &[u8], shape: &mut ParsedShape) -> Result<(), ParseError> {
    for field in ProtoIter::new(data) {
        let field = field?;
        if field.field_number == SHAPE_DIM {
            if let FieldData::Bytes(dim_data) = field.data {
                parse_shape_dim(dim_data, shape)?;
            }
        }
    }
    Ok(())
}

/// Parse a TensorShapeProto.Dimension message.
fn parse_shape_dim(data: &[u8], shape: &mut ParsedShape) -> Result<(), ParseError> {
    for field in ProtoIter::new(data) {
        let field = field?;
        if field.field_number == DIM_VALUE {
            if (shape.ndim as usize) < MAX_DIMS {
                shape.dims[shape.ndim as usize] = protobuf::field_as_i64(&field);
                shape.ndim += 1;
            }
        }
    }
    Ok(())
}

// =============================================================================
// Graph building (borrowed parse result -> owned graph)
// =============================================================================

/// Convert a `ParsedOnnx` into an owned `OperatorGraph`.
pub fn build_graph(parsed: &ParsedOnnx) -> Result<OperatorGraph, LoadError> {
    let mut graph = OperatorGraph::EMPTY;

    for i in 0..parsed.node_count {
        if i >= MAX_GRAPH_NODES {
            break;
        }
        let pnode = &parsed.nodes[i];
        let op_type = OpType::from_name(pnode.op_type.as_bytes());

        let mut gnode = GraphNode::EMPTY;
        gnode.op_type = op_type;
        gnode.name = TensorName::from_bytes(pnode.name.as_bytes());
        gnode.attrs = pnode.attrs;

        let in_count = core::cmp::min(
            core::cmp::min(pnode.input_count as usize, MAX_NODE_INPUTS_PARSE),
            MAX_NODE_INPUTS,
        );
        for j in 0..in_count {
            gnode.inputs[j] = TensorName::from_bytes(pnode.inputs[j].as_bytes());
        }
        gnode.input_count = in_count as u8;

        let out_count = core::cmp::min(
            core::cmp::min(pnode.output_count as usize, MAX_NODE_OUTPUTS_PARSE),
            MAX_NODE_OUTPUTS,
        );
        for j in 0..out_count {
            gnode.outputs[j] = TensorName::from_bytes(pnode.outputs[j].as_bytes());
        }
        gnode.output_count = out_count as u8;

        graph.nodes[graph.node_count] = gnode;
        graph.node_count += 1;
    }

    // Convert graph inputs (skip initializers — they appear as inputs too in ONNX)
    let mut real_input_count = 0;
    for i in 0..parsed.input_count {
        let vi = &parsed.inputs[i];
        let is_initializer = (0..parsed.initializer_count)
            .any(|j| parsed.initializers[j].name.as_bytes() == vi.name.as_bytes());
        if is_initializer {
            continue;
        }
        if real_input_count >= MAX_GRAPH_IO {
            break;
        }
        graph.input_names[real_input_count] = TensorName::from_bytes(vi.name.as_bytes());
        graph.input_shapes[real_input_count] = parsed_shape_to_tensor_shape(&vi.shape, vi.elem_type)?;
        real_input_count += 1;
    }
    graph.input_count = real_input_count;

    for i in 0..parsed.output_count {
        if i >= MAX_GRAPH_IO {
            break;
        }
        let vi = &parsed.outputs[i];
        graph.output_names[i] = TensorName::from_bytes(vi.name.as_bytes());
        graph.output_shapes[i] = parsed_shape_to_tensor_shape(&vi.shape, vi.elem_type)?;
    }
    graph.output_count = parsed.output_count;

    Ok(graph)
}

/// Convert the shape of a graph input or output to a TensorShape. A zero or
/// negative dimension stands for a dynamic one and becomes 1. A dimension or an
/// element count that does not fit u32 is refused: cut to u32 it could become 0,
/// which Flatten divides by (#1700).
fn parsed_shape_to_tensor_shape(ps: &ParsedShape, dt: OnnxDataType)
        -> Result<TensorShape, LoadError> {
    let mut ts = TensorShape::EMPTY;
    ts.elem_type = ElemType::from_onnx(dt as u32);
    let ndim = core::cmp::min(ps.ndim as usize, MAX_DIMS);
    let mut count: u32 = 1;
    for i in 0..ndim {
        let dim = u32::try_from(ps.dims[i].max(1)).map_err(|_| LoadError::CorruptedData)?;
        count = count.checked_mul(dim).ok_or(LoadError::CorruptedData)?;
        ts.dims[i] = dim;
    }
    ts.ndim = ndim as u8;
    Ok(ts)
}

#[cfg(test)]
mod tests {
    use super::*;

    static MNIST: &[u8] = include_bytes!("../../../models/test/mnist.onnx");

    /// #1086: Conv / MaxPool attributes reach the graph. The ONNX-zoo
    /// MNIST model has auto_pad=SAME_UPPER 5x5 Convs, a 2x2/2 pool and a
    /// 3x3/3 pool; the engine used to run them with pad 0 and 2x2 pools.
    #[test]
    fn mnist_conv_and_pool_attributes_are_parsed() {
        let parsed = parse_onnx(MNIST).expect("parse mnist.onnx");
        let graph = build_graph(&parsed).expect("build graph");
        let mut convs = 0;
        let mut pools = [[0u16; 4]; 2];
        let mut n_pools = 0;
        for node in graph.nodes.iter().take(graph.node_count) {
            match node.op_type {
                OpType::Conv => {
                    convs += 1;
                    assert_eq!(node.attrs.auto_pad, AutoPad::SameUpper);
                    assert_eq!(node.attrs.kernel_shape, [5, 5]);
                    assert_eq!(node.attrs.strides, [1, 1]);
                    assert_eq!(node.attrs.dilations, [1, 1]);
                    assert_eq!(node.attrs.group, 1);
                    assert!(!node.attrs.unsupported);
                }
                OpType::MaxPool => {
                    let a = &node.attrs;
                    assert!(a.has_kernel_shape && a.has_strides && !a.unsupported);
                    assert_eq!(a.auto_pad, AutoPad::NotSet);
                    assert_eq!(a.pads, [0; 4]);
                    pools[n_pools] = [a.kernel_shape[0], a.kernel_shape[1],
                                      a.strides[0], a.strides[1]];
                    n_pools += 1;
                }
                _ => assert_eq!(node.attrs, NodeAttrs::EMPTY),
            }
        }
        assert_eq!(convs, 2);
        assert_eq!(n_pools, 2);
        assert_eq!(pools, [[2, 2, 2, 2], [3, 3, 3, 3]]);
    }

    /// AttributeProto encoding, one varint per `ints` entry (unpacked)
    /// and packed, plus values the CPU ops cannot represent.
    #[test]
    fn attribute_parsing_edge_cases() {
        // name="strides" (field 1), ints 2 and 3 unpacked (field 8, varint).
        let unpacked = [0x0A, 7, b's', b't', b'r', b'i', b'd', b'e', b's', 0x40, 2, 0x40, 3];
        let mut a = NodeAttrs::EMPTY;
        parse_attribute(&unpacked, &mut a).unwrap();
        assert!(a.has_strides && !a.unsupported);
        assert_eq!(a.strides, [2, 3]);

        // name="pads", packed ints [1,2,1,2] (field 8, length-delimited).
        let packed = [0x0A, 4, b'p', b'a', b'd', b's', 0x42, 4, 1, 2, 1, 2];
        let mut a = NodeAttrs::EMPTY;
        parse_attribute(&packed, &mut a).unwrap();
        assert_eq!(a.pads, [1, 2, 1, 2]);
        assert!(!a.unsupported);

        // A 3-D kernel_shape is not representable.
        let k3 = [0x0A, 12, b'k', b'e', b'r', b'n', b'e', b'l', b'_', b's', b'h', b'a', b'p', b'e',
                  0x42, 3, 3, 3, 3];
        let mut a = NodeAttrs::EMPTY;
        parse_attribute(&k3, &mut a).unwrap();
        assert!(a.unsupported);

        // auto_pad="SAME_LOWER" (field 4, string); ceil_mode=1 (field 3).
        let lower = [0x0A, 8, b'a', b'u', b't', b'o', b'_', b'p', b'a', b'd',
                     0x22, 10, b'S', b'A', b'M', b'E', b'_', b'L', b'O', b'W', b'E', b'R'];
        let mut a = NodeAttrs::EMPTY;
        parse_attribute(&lower, &mut a).unwrap();
        assert_eq!(a.auto_pad, AutoPad::SameLower);
        let ceil = [0x0A, 9, b'c', b'e', b'i', b'l', b'_', b'm', b'o', b'd', b'e', 0x18, 1];
        let mut a = NodeAttrs::EMPTY;
        parse_attribute(&ceil, &mut a).unwrap();
        assert!(a.unsupported);

        // A negative pad (int64 varint of -1) is not representable.
        let neg = [0x0A, 4, b'p', b'a', b'd', b's',
                   0x40, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x01,
                   0x40, 0, 0x40, 0, 0x40, 0];
        let mut a = NodeAttrs::EMPTY;
        parse_attribute(&neg, &mut a).unwrap();
        assert!(a.unsupported);
    }

    #[test]
    fn resolve_pads_matches_onnx_same_rules() {
        // MNIST: 28 / 14 input, 5x5 kernel, stride 1 -> 2 on each side.
        assert_eq!(resolve_pads(AutoPad::SameUpper, (0, 0), 28, 5, 1, 1), Some((2, 2)));
        assert_eq!(resolve_pads(AutoPad::SameUpper, (0, 0), 14, 5, 1, 1), Some((2, 2)));
        // Odd total: UPPER puts the extra element at the end, LOWER at the start.
        assert_eq!(resolve_pads(AutoPad::SameUpper, (0, 0), 28, 4, 1, 1), Some((1, 2)));
        assert_eq!(resolve_pads(AutoPad::SameLower, (0, 0), 28, 4, 1, 1), Some((2, 1)));
        // Stride 2: out = ceil(7/2) = 4, need (4-1)*2 + 3 = 9, total 2.
        assert_eq!(resolve_pads(AutoPad::SameUpper, (0, 0), 7, 3, 2, 1), Some((1, 1)));
        // A 2x2 / stride-2 pool on an even size needs none: MaxPool
        // accepts SAME_* exactly when this is (0, 0).
        assert_eq!(resolve_pads(AutoPad::SameUpper, (0, 0), 28, 2, 2, 1), Some((0, 0)));
        assert_eq!(resolve_pads(AutoPad::SameUpper, (0, 0), 27, 2, 2, 1), Some((0, 1)));
        // Explicit and VALID.
        assert_eq!(resolve_pads(AutoPad::NotSet, (1, 3), 28, 5, 1, 1), Some((1, 3)));
        assert_eq!(resolve_pads(AutoPad::Valid, (1, 3), 28, 5, 1, 1), Some((0, 0)));
        // Degenerate.
        assert_eq!(resolve_pads(AutoPad::SameUpper, (0, 0), 28, 5, 0, 1), None);
        assert_eq!(resolve_pads(AutoPad::SameUpper, (0, 0), 28, 0, 1, 1), None);
    }
}
