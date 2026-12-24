# Log of the final benchmark (#1744)

Times are UTC. Deviations from [`METHOD.md`](METHOD.md) and events that touch the
evidence.

- 2026-12-24: plan and tools committed before the preparation boot. `final_tables.py`
  was tried on the published data and gives the published medians and claims.
- 01:34-01:40, preparation boot (not counted): versions, model files, prompts and the
  client script are the published ones; all four servers started and answered.
- 01:41-02:19, boot 1 (llama.cpp first): complete. The Llama/llama.cpp idle window
  after the load had 87.7 % coverage (two gaps in the plug's readings at 02:04:57 and
  02:05:03) and was repeated on the same boot at 02:17:25.
- 02:19-02:55, boot 2 (Ollama first): the over-current counter `oc3_event_cnt` went
  from 0 to 1 between 02:44:54 and 02:48:48, in the Ollama/Llama energy run. All clock
  and mode read-backs were right. By the rule in `METHOD.md` that runtime's results are
  void and the boot is repeated. Decided at 02:57, before any table with boot 2 was
  made: the repeat (boot 6, the same order) replaces boot 2 **as a whole**, so that
  every figure comes from the same five boots (1, 3, 4, 5, 6). Boot 2's data stay in
  the raw files. The published runs did not record these counters, so whether such an
  event happened in them is unknown.
