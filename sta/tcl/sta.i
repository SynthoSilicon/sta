// sta's SWIG declarations, %include'd into the le_tcl module (TCL_SWIG).
// These take and return plain C types; the procs in tcl/*.tcl wrap them.
// A function returning int returns 0 on success and 1 on failure, with the
// reason in sta_last_error_cmd().
%{
int sta_reset_cmd();
const char *sta_last_error_cmd();
int sta_check_message_id_cmd(const char *id);
int sta_suppress_message_cmd(const char *id);
int sta_unsuppress_message_cmd(const char *id);
int sta_set_message_limit_cmd(const char *id, int limit);
const char *sta_report_messages_cmd();
const char *sta_check_command_names_cmd(const char *commands, const char *generated);
int sta_set_option_cmd(const char *name, const char *value);
int sta_read_liberty_cmd(const char *files, const char *skip, int verbose);
int sta_report_lib_cmd(const char *library, const char *cells, int unsupported);
const char *sta_take_output_cmd();
int sta_link_cmd(const char *top, int allow_black_boxes);
int sta_sdc_begin_cmd(const char *mode);
const char *sta_sdc_command_names_cmd();
int sta_sdc_exec_cmd(const char *mode, const char *source, const char *version, int continue_on_error, const char *cmdline);
int sta_sdc_end_cmd(const char *mode, const char *file, const char *version);
int sta_write_sdc_cmd(const char *mode, const char *file);
int sta_set_active_scenarios_cmd(const char *names);
int sta_report_scenarios_cmd();
const char *sta_last_result_cmd();
%}

int sta_reset_cmd();
const char *sta_last_error_cmd();
int sta_check_message_id_cmd(const char *id);
int sta_suppress_message_cmd(const char *id);
int sta_unsuppress_message_cmd(const char *id);
int sta_set_message_limit_cmd(const char *id, int limit);
const char *sta_report_messages_cmd();
const char *sta_check_command_names_cmd(const char *commands, const char *generated);
int sta_set_option_cmd(const char *name, const char *value);
int sta_read_liberty_cmd(const char *files, const char *skip, int verbose);
int sta_report_lib_cmd(const char *library, const char *cells, int unsupported);
const char *sta_take_output_cmd();
int sta_link_cmd(const char *top, int allow_black_boxes);
int sta_sdc_begin_cmd(const char *mode);
const char *sta_sdc_command_names_cmd();
int sta_sdc_exec_cmd(const char *mode, const char *source, const char *version, int continue_on_error, const char *cmdline);
int sta_sdc_end_cmd(const char *mode, const char *file, const char *version);
int sta_write_sdc_cmd(const char *mode, const char *file);
int sta_set_active_scenarios_cmd(const char *names);
int sta_report_scenarios_cmd();
const char *sta_last_result_cmd();
