// sta's SWIG declarations, %include'd into the le_tcl module (TCL_SWIG).
// These take and return plain C types; the procs in tcl/*.tcl wrap them.
// A function returning int returns 0 on success and 1 on failure, with the
// reason in sta_last_error_cmd().
%{
int sta_reset_cmd();
const char *sta_last_error_cmd();
int sta_check_message_id_cmd(const char *id);
int sta_mute_cmd(const char *id);
int sta_unmute_cmd(const char *id);
int sta_set_message_limit_cmd(const char *id, int limit);
const char *sta_message_counts_cmd();
const char *sta_check_command_names_cmd(const char *commands, const char *generated);
int sta_set_option_cmd(const char *name, const char *value);
const char *sta_take_output_cmd();
int sta_bind_cmd(const char *top, int allow_black_boxes);
int sta_sdc_begin_cmd(const char *mode);
const char *sta_sdc_command_names_cmd();
int sta_sdc_exec_cmd(const char *mode, const char *source, const char *version, int continue_on_error, const char *cmdline);
int sta_sdc_end_cmd(const char *mode, const char *file, const char *version);
int sta_write_sdc_cmd(const char *mode, const char *file);
int sta_use_scenarios_cmd(const char *names);
int sta_show_scenarios_cmd();
int sta_explain_delay_cmd(const char *from, const char *to, const char *scenario, int min);
int sta_run_cmd(const char *args);
int sta_paths_cmd(const char *args, const char *date);
int sta_crosstalk_nets_cmd(const char *args, const char *date);
int sta_glitches_cmd(const char *args, const char *date);
int sta_limits_cmd(const char *args, const char *date);
int sta_clock_pulses_cmd(const char *args, const char *date);
int sta_audit_cmd(const char *args, const char *date);
int sta_write_spice_decks_cmd(const char *args);
int sta_run_spice_correlation_cmd(const char *args);
int sta_read_spice_correlation_cmd(const char *args);
int sta_show_spice_correlation_cmd(const char *args, const char *date);
const char *sta_last_result_cmd();
%}

int sta_reset_cmd();
const char *sta_last_error_cmd();
int sta_check_message_id_cmd(const char *id);
int sta_mute_cmd(const char *id);
int sta_unmute_cmd(const char *id);
int sta_set_message_limit_cmd(const char *id, int limit);
const char *sta_message_counts_cmd();
const char *sta_check_command_names_cmd(const char *commands, const char *generated);
int sta_set_option_cmd(const char *name, const char *value);
const char *sta_take_output_cmd();
int sta_bind_cmd(const char *top, int allow_black_boxes);
int sta_sdc_begin_cmd(const char *mode);
const char *sta_sdc_command_names_cmd();
int sta_sdc_exec_cmd(const char *mode, const char *source, const char *version, int continue_on_error, const char *cmdline);
int sta_sdc_end_cmd(const char *mode, const char *file, const char *version);
int sta_write_sdc_cmd(const char *mode, const char *file);
int sta_use_scenarios_cmd(const char *names);
int sta_show_scenarios_cmd();
int sta_explain_delay_cmd(const char *from, const char *to, const char *scenario, int min);
int sta_run_cmd(const char *args);
int sta_paths_cmd(const char *args, const char *date);
int sta_crosstalk_nets_cmd(const char *args, const char *date);
int sta_glitches_cmd(const char *args, const char *date);
int sta_limits_cmd(const char *args, const char *date);
int sta_clock_pulses_cmd(const char *args, const char *date);
int sta_audit_cmd(const char *args, const char *date);
int sta_write_spice_decks_cmd(const char *args);
int sta_run_spice_correlation_cmd(const char *args);
int sta_read_spice_correlation_cmd(const char *args);
int sta_show_spice_correlation_cmd(const char *args, const char *date);
const char *sta_last_result_cmd();
