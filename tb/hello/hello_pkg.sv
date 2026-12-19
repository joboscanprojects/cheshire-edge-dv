// Copyright 2026 Joboscan Projects SL
// SPDX-License-Identifier: Apache-2.0
//
package hello_pkg;
  import uvm_pkg::*;
  `include "uvm_macros.svh"

  class hello_test extends uvm_test;
    `uvm_component_utils(hello_test)
    function new(string name, uvm_component parent);
      super.new(name, parent);
    endfunction

    task run_phase(uvm_phase phase);
      phase.raise_objection(this);
      `uvm_info("HELLO", "hello_uvm from cheshire-edge-dv", UVM_LOW)
      #10ns;
      if ($test$plusargs("FAIL")) `uvm_error("HELLO", "injected failure")
      phase.drop_objection(this);
    endtask
  endclass
endpackage
