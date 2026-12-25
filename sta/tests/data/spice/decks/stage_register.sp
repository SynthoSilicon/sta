* STA stage deck: r1/CK rise to r1/Q rise
* Scenario default, late delays
* Measured, with STA's nominal value in seconds:
*   d_0 = 1.09995732e-10 delay r1/CK rise to r1/Q rise
*   s_0 = 3.44498883e-11 slew r1/Q rise
*   d_1 = 1.09995732e-10 delay r1/CK rise to u1/A rise
*   s_1 = 3.44498883e-11 slew u1/A rise
*   d_2 = 1.09995732e-10 delay r1/CK rise to u2/A2 rise
*   s_2 = 3.44498883e-11 slew u2/A2 rise
.lib 'DATA/models.lib' tt
.include 'DATA/cells.sp'
.temp 25

.param v_VDD=0.9
V_VDD VDD 0 'v_VDD'
.param v_VSS=0
V_VSS VSS 0 'v_VSS'

* r1/CK: rise at 1.81061982e-09 s
V_r1_CK r1_CK 0 PWL( 0 0 1.81061982e-09 0 1.95694943e-09 0.9 )
* r1: CK rise to Q rise
V_r1_RN r1_RN 0 PWL( 0 0 9.05309911e-10 0 1.05163952e-09 0.9 )
Xr1 VDD r1_CK r1_RN r1_Q VDD VSS DFFR_X1
* net q1
C1 u1_Z 0 1.01e-14
Xu1 r1_Q VDD u1_Z VDD VSS NAND2_X1
C2 u2_Z 0 1.5e-15
Xu2 VSS r1_Q VSS u2_Z VDD VSS AOI21_X1

.tran 1e-12 2.71618643e-09
.save v(r1_CK) v(r1_Q)
.meas tran d_0 TRIG v(r1_CK) VAL=0.45 TD=1.81061982e-09 RISE=1
+ TARG v(r1_Q) VAL=0.45 TD=1.81061982e-09 RISE=1
.meas tran s_0 TRIG v(r1_Q) VAL=0.18 TD=1.81061982e-09 RISE=1
+ TARG v(r1_Q) VAL=0.72 TD=1.81061982e-09 RISE=1
.meas tran d_1 TRIG v(r1_CK) VAL=0.45 TD=1.81061982e-09 RISE=1
+ TARG v(r1_Q) VAL=0.45 TD=1.81061982e-09 RISE=1
.meas tran s_1 TRIG v(r1_Q) VAL=0.18 TD=1.81061982e-09 RISE=1
+ TARG v(r1_Q) VAL=0.72 TD=1.81061982e-09 RISE=1
.meas tran d_2 TRIG v(r1_CK) VAL=0.45 TD=1.81061982e-09 RISE=1
+ TARG v(r1_Q) VAL=0.45 TD=1.81061982e-09 RISE=1
.meas tran s_2 TRIG v(r1_Q) VAL=0.18 TD=1.81061982e-09 RISE=1
+ TARG v(r1_Q) VAL=0.72 TD=1.81061982e-09 RISE=1
.end
