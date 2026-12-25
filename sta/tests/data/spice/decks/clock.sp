* STA clock deck: clk rise to r2/CK rise
* Scenario default, early delays
* Measured, with STA's nominal value in seconds:
*   a_1 = 0 arrival clk rise to c0/A rise
*   d_1 = 0 delay clk rise to c0/A rise
*   s_1 = 3.75e-11 slew c0/A rise
*   a_2 = 4.6365e-11 arrival clk rise to c0/Z rise
*   d_2 = 4.6365e-11 delay c0/A rise to c0/Z rise
*   s_2 = 3.77925e-11 slew c0/Z rise
*   a_3 = 4.6365e-11 arrival clk rise to r2/CK rise
*   d_3 = 0 delay c0/Z rise to r2/CK rise
*   s_3 = 3.77925e-11 slew r2/CK rise
.lib 'DATA/models.lib' tt
.include 'DATA/cells.sp'
.temp 25

.param v_VDD=0.9
V_VDD VDD 0 'v_VDD'
.param v_VSS=0
V_VSS VSS 0 'v_VSS'

* net clk
* clk: rise at 4.4468e-10 s
V_clk clk 0 PWL( 0 0 4.4468e-10 0 5.0718e-10 0.9 )
* c0: A rise to Z rise
Xc0 clk c0_Z VDD VSS CKBUF_X1
* net k
C1 cg_GCK 0 3.8e-15
Xcg c0_Z VSS cg_GCK VDD VSS ICG_X1
C2 r2_Q 0 2e-15
Xr2 VSS c0_Z r2_Q VDD VSS DFF_X1

.tran 1e-12 8.90417e-10
.save v(c0_Z) v(clk)
.meas tran a_1 TRIG v(clk) VAL=0.45 TD=4.4468e-10 RISE=1
+ TARG v(clk) VAL=0.45 TD=4.4468e-10 RISE=1
.meas tran d_1 TRIG v(clk) VAL=0.45 TD=4.4468e-10 RISE=1
+ TARG v(clk) VAL=0.45 TD=4.4468e-10 RISE=1
.meas tran s_1 TRIG v(clk) VAL=0.18 TD=4.4468e-10 RISE=1
+ TARG v(clk) VAL=0.72 TD=4.4468e-10 RISE=1
.meas tran a_2 TRIG v(clk) VAL=0.45 TD=4.4468e-10 RISE=1
+ TARG v(c0_Z) VAL=0.45 TD=4.4468e-10 RISE=1
.meas tran d_2 TRIG v(clk) VAL=0.45 TD=4.4468e-10 RISE=1
+ TARG v(c0_Z) VAL=0.45 TD=4.4468e-10 RISE=1
.meas tran s_2 TRIG v(c0_Z) VAL=0.18 TD=4.4468e-10 RISE=1
+ TARG v(c0_Z) VAL=0.72 TD=4.4468e-10 RISE=1
.meas tran a_3 TRIG v(clk) VAL=0.45 TD=4.4468e-10 RISE=1
+ TARG v(c0_Z) VAL=0.45 TD=4.4468e-10 RISE=1
.meas tran d_3 TRIG v(c0_Z) VAL=0.45 TD=4.4468e-10 RISE=1
+ TARG v(c0_Z) VAL=0.45 TD=4.4468e-10 RISE=1
.meas tran s_3 TRIG v(c0_Z) VAL=0.18 TD=4.4468e-10 RISE=1
+ TARG v(c0_Z) VAL=0.72 TD=4.4468e-10 RISE=1
.end
