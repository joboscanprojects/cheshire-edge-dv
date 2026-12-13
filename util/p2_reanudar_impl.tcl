set xilinx_root [file normalize target/xilinx]
set project_root ${xilinx_root}/build/genesys2.cheshire
set proj cheshire
set board genesys2
source ${xilinx_root}/scripts/common.tcl

open_project ${project_root}/${proj}.xpr
set num_jobs 8
open_run synth_1

file mkdir ${project_root}/reports.synth
report_utilization -file ${project_root}/reports.synth/utilization.rpt -hierarchical

insert_ilas {soc_clk}

set_property strategy Performance_ExtraTimingOpt [get_runs impl_1]
set_property STEPS.POST_ROUTE_PHYS_OPT_DESIGN.IS_ENABLED true [get_runs impl_1]

reset_run impl_1
launch_runs -jobs $num_jobs impl_1 -to_step write_bitstream
wait_on_run impl_1
open_run impl_1

file mkdir ${project_root}/reports.impl
report_utilization    -file ${project_root}/reports.impl/utilization.rpt   -hierarchical
report_timing         -file ${project_root}/reports.impl/timing_worst.rpt  -nworst 1 -delay_type max -sort_by group
report_timing_summary -file ${project_root}/reports.impl/timing_summary.rpt

file mkdir ${xilinx_root}/out
file copy -force ${project_root}/${proj}.runs/impl_1/cheshire_top_xilinx.bit ${xilinx_root}/out/${proj}.${board}.bit
file copy -force ${project_root}/${proj}.runs/impl_1/cheshire_top_xilinx.ltx ${xilinx_root}/out/${proj}.${board}.ltx

set trep [report_timing_summary -no_header -no_detailed_paths -return_string]
if { [string match -nocase {*timing constraints are met*} $trep] } {
    puts "P2: TIMING OK, bitstream en target/xilinx/out/cheshire.genesys2.bit"
} else {
    puts "P2: TIMING NO CUMPLE (mira reports.impl/timing_worst.rpt)"
}
