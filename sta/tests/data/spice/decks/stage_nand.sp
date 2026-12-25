* STA stage deck: u1/A rise to u1/Z fall
* Scenario default, late delays
* Measured, with STA's nominal value in seconds:
*   d_0 = 5.93293274e-11 delay u1/A rise to u1/Z fall
*   s_0 = 5.99551992e-11 slew u1/Z fall
*   d_1 = 6.33791749e-11 delay u1/A rise to side/A fall
*   s_1 = 5.99977634e-11 slew side/A fall
*   d_2 = 6.54291587e-11 delay u1/A rise to u2/A1 fall
*   s_2 = 6.00023203e-11 slew u2/A1 fall
.lib 'DATA/models.lib' tt
.include 'DATA/cells.sp'
.temp 25

.param v_VDD=0.9
V_VDD VDD 0 'v_VDD'
.param v_VSS=0
V_VSS VSS 0 'v_VSS'

* u1/A: rise at 6.30873786e-10 s
V_u1_A u1_A 0 PWL( 0 0 6.30873786e-10 0 6.88290266e-10 0.9 )
* u1: A rise to Z fall
Xu1 u1_A VDD u1_Z VDD VSS NAND2_X1
* net n1
R1 u1_Z n1_1 500
R2 n1_1 n1_2 500
C3 u1_Z 0 2e-15
C4 n1_1 0 2e-15
C5 n1_2 0 2e-15
C6 side_Z 0 2.3e-15
Xside n1_1 side_Z VDD VSS INV_X1
C7 u2_Z 0 1.5e-15
Xu2 n1_2 VSS VSS u2_Z VDD VSS AOI21_X1

.tran 1e-12 1.26252727e-09
.save v(n1_1) v(n1_2) v(u1_A) v(u1_Z)
.meas tran d_0 TRIG v(u1_A) VAL=0.45 TD=6.30873786e-10 RISE=1
+ TARG v(u1_Z) VAL=0.45 TD=6.30873786e-10 FALL=1
.meas tran s_0 TRIG v(u1_Z) VAL=0.72 TD=6.30873786e-10 FALL=1
+ TARG v(u1_Z) VAL=0.18 TD=6.30873786e-10 FALL=1
.meas tran d_1 TRIG v(u1_A) VAL=0.45 TD=6.30873786e-10 RISE=1
+ TARG v(n1_1) VAL=0.45 TD=6.30873786e-10 FALL=1
.meas tran s_1 TRIG v(n1_1) VAL=0.72 TD=6.30873786e-10 FALL=1
+ TARG v(n1_1) VAL=0.18 TD=6.30873786e-10 FALL=1
.meas tran d_2 TRIG v(u1_A) VAL=0.45 TD=6.30873786e-10 RISE=1
+ TARG v(n1_2) VAL=0.45 TD=6.30873786e-10 FALL=1
.meas tran s_2 TRIG v(n1_2) VAL=0.72 TD=6.30873786e-10 FALL=1
+ TARG v(n1_2) VAL=0.18 TD=6.30873786e-10 FALL=1
.end
