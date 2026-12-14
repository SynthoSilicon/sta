Static Timine Analysis Engine
=============================

I would like to build an STA engine for Layout Engine that has the following features:

* Liberty format parsing including NLDM, CCS and LVF modelling types
* Synopsys Design Constraints (SDC) parser - fully functional covering all commands
* Multiple concurrent scenario support, i.e. combinations of modes and PVTs
* UPF support for multi-voltage analysis
* C++ API for other Layout Engine extensions to query timing properties of database objects
* Timing path calculation with delay components including incremental delay, user derates (from SDC), OCV derates (such as SOCV, AOCV etc), x-talk deltas and anymore you can think of
* Multi-threaded using the max_concurrency setting from Layout Engine
* Net RC values will be provided by a separate extraction extension, including coupling capacitance required for x-talk calculations
* Generate readable and nively formatted reports in text format
* Timing data should not persist with the database
* x-talk calculation should include glitch analysis (i.e. bumps over a threshold) and delay deltas used in timing reports
* Incremental timing updates, when object and SDC data changes, affected timing paths can be re-calculated without re-timing the whole design.

The final engine will be correlated to SPICE, so please plan a way to do that. The correlation should be a feature of the engine that an end user can run against their propritory SPICE models. For example, for each timing path, generate a SPICE deck that measures the exact values we are trying to correlate i.e. setup, hold, recovery, removal etc.

This is a large and complex path, so please do deep research and spend as much time as required to create a plan for Open 5.5 medium to implement. Call the plan `plans/PLAN.md`. Once the plan is approved, create issues in github.

It is important to cover all the items above. If for some reason you cannot implement something, then please note it as a github issue requiring further research.

If a Layout Engine feature is required, then we can also implement that too.







