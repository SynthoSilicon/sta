* Transistor netlists of the synthetic library's cells, written for STA's tests.
.subckt n_ d g s VSS
M1 d g s VSS nch w=200n l=40n ad=0.02p as=0.02p pd=0.6u ps=0.6u
.ends
.subckt p_ d g s VDD
M1 d g s VDD pch w=400n l=40n ad=0.04p as=0.04p pd=1u ps=1u
.ends
.subckt inv_ a z VDD VSS
Xn z a VSS VSS n_
Xp z a VDD VDD p_
.ends
.subckt nand_ a b z VDD VSS
Xn1 z a m VSS n_
Xn2 m b VSS VSS n_
Xp1 z a VDD VDD p_
Xp2 z b VDD VDD p_
.ends
* Passes a to z while c is 1 and cn 0.
.subckt pass_ a z c cn VDD VSS
Xn a c z VSS n_
Xp a cn z VDD p_
.ends

.subckt INV_X1 A Z VDD VSS
X1 A Z VDD VSS inv_
.ends
.subckt INV_X2 A Z VDD VSS
X1 A Z VDD VSS inv_
X2 A Z VDD VSS inv_
.ends
.subckt BUF_X1 A Z VDD VSS
X1 A n VDD VSS inv_
X2 n Z VDD VSS inv_
.ends
.subckt CKBUF_X1 A Z VDD VSS
X1 A n VDD VSS inv_
X2 n Z VDD VSS inv_
.ends
.subckt NAND2_X1 A B Z VDD VSS
X1 A B Z VDD VSS nand_
.ends
.subckt AOI21_X1 A1 A2 B Z VDD VSS
Xn1 Z A1 m VSS n_
Xn2 m A2 VSS VSS n_
Xn3 Z B VSS VSS n_
Xp1 h A1 VDD VDD p_
Xp2 h A2 VDD VDD p_
Xp3 Z B h VDD p_
.ends
.subckt TBUF_X1 A EN Z VDD VSS
X1 A an VDD VSS inv_
X2 EN enn VDD VSS inv_
Xn1 Z an m VSS n_
Xn2 m EN VSS VSS n_
Xp1 h an VDD VDD p_
Xp2 Z enn h VDD p_
.ends
.subckt TIEHI_X1 Z VDD VSS
Xp Z VSS VDD VDD p_
.ends
* A latch: open while c is 1.
.subckt latch_ d q c cn rn VDD VSS
X1 d m c cn VDD VSS pass_
X2 m qn VDD VSS inv_
X3 qn rn mf VDD VSS nand_rn_
X4 mf m cn c VDD VSS pass_
X5 qn q VDD VSS inv_
.ends
* Not a, but 0 while rn is 0.
.subckt nand_rn_ a rn z VDD VSS
X1 a an VDD VSS inv_
X2 an rn zn VDD VSS nand_
X3 zn z VDD VSS inv_
.ends
.subckt clocks_ CK c cn VDD VSS
X1 CK cn VDD VSS inv_
X2 cn c VDD VSS inv_
.ends
.subckt DFF_X1 D CK Q VDD VSS
Xc CK c cn VDD VSS clocks_
Xm D m cn c VDD VDD VSS latch_
Xs m Q c cn VDD VDD VSS latch_
.ends
.subckt DFFR_X1 D CK RN Q VDD VSS
Xc CK c cn VDD VSS clocks_
Xg D RN dn VDD VSS nand_
Xi dn d VDD VSS inv_
Xm d m cn c RN VDD VSS latch_
Xh m RN sn VDD VSS nand_
Xj sn s VDD VSS inv_
Xs s Q c cn RN VDD VSS latch_
.ends
.subckt LATCH_X1 D G Q VDD VSS
Xc G c cn VDD VSS clocks_
Xl D Q c cn VDD VDD VSS latch_
.ends
.subckt ICG_X1 CK E GCK VDD VSS
Xc CK c cn VDD VSS clocks_
Xl E q cn c VDD VDD VSS latch_
X1 q CK gn VDD VSS nand_
X2 gn GCK VDD VSS inv_
.ends

* From VDDL to VDD: a cross-coupled pair pulled down by A and its inverse, and a buffer.
.subckt LSLH_MV_X1 A Z VDDL VDD VSS
X1 A an VDDL VSS inv_
Xn1 z1 A VSS VSS n_
Xn2 z1 A VSS VSS n_
Xn3 z2 an VSS VSS n_
Xn4 z2 an VSS VSS n_
Xp1 z1 z2 VDD VDD p_
Xp2 z2 z1 VDD VDD p_
X2 z2 zn VDD VSS inv_
X3 zn Z VDD VSS inv_
.ends
