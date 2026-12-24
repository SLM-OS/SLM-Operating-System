//! Small Language Model runtime support.
//!
//! Includes the GGUF v3 parser, BBPE tokenizer, INT4 dequantization
//! kernels, transformer ops, KV cache, and decoder. See
//! `docs/design/slm-integration.md` for the full spec.

#![cfg(feature = "slm")]

pub mod act_diff;
pub mod backend_stats;
mod bpe;
pub mod chat_template;
pub mod decoder;
pub mod fixture_check;
pub mod forward;
pub mod gpu_program;
pub mod gguf;
pub mod naive_ref;
pub mod golden;
pub mod access_trace;
pub mod kv_cache;
#[cfg(test)]
pub mod numerics_probe;
#[cfg(test)]
mod oom_tests;
pub mod output_check;
#[cfg(feature = "weight_pager")]
pub mod pager;
pub mod registry;
pub mod sampler;
#[cfg(test)]
mod sampler_bench;
pub mod session;
pub mod telemetry;
pub mod tokenizer;
#[cfg(test)]
mod tokenizer_corpus;
#[cfg(test)]
mod tokenizer_diff;
mod unicode_tables;
