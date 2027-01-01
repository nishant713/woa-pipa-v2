pipabtn.sys: correction filter for the side buttons (upper filter on ACPI\ACPI0011, between mshidkmdf and hidinterrupt).
Windows' hidinterrupt flips a button's state per interrupt and never reads the button. One lost edge inverts it until the next
restart: a short tap ends as "held" and Windows bugchecks with 0x1C8 after 7 s (1 Jan 2027, 21:32).
pipabtn reads PM8150 PON 0x0810 (bit 0 power, bit 1 volume down) at each report and every 150 ms while a button counts as pressed.
Install: service pipabtn (demand start), UpperFilters of ACPI\ACPI0011\0 = pipabtn, mshidkmdf (this order). Way back: UpperFilters = mshidkmdf.
Parameters: Enable (1), Trial (1 = first start, becomes 2 before it runs; 2 = unconfirmed, filter stands aside; set 0 once confirmed).
Tests: tests/test.c (logic), tests/drv.c with tests/mock (the real driver code against a simulated Windows).
