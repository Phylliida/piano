// Bench cradles for pcb/tile.kicad_pcb and hub/hub.kicad_pcb.
// The boards sit B.Cu up. XY is the KiCad position relative to the
// minimum X and Y of each Edge.Cuts outline. Dimensions are in mm.
// Export one cradle with `-D 'part="tile"'` or `-D 'part="hub"'`.

/* [Part] */
part = "tile";  // [tile,hub]

/* [Fit] */
edge_clearance = 0.45;
component_clearance = 18;
pcb_thickness = 1.6;

/* [Hidden] */
base_thickness = 3;
frame_width = 6;
stop_thickness = 3;
margin = edge_clearance + stop_thickness + 0.35;
seat_z = base_thickness + component_clearance;
stop_height = seat_z + pcb_thickness + 0.6;
anchor_height = seat_z + pcb_thickness;
anchor_reach = 10.5;
anchor_depth = 10;
tie_slot_width = 3.8;
tie_slot_height = 2.4;

// Bounding boxes from Edge.Cuts. The tile has stepped N and S edges.
tile_size = [161.616108, 129.525];
hub_size = [39.3, 78.025];

module base_frame(size, rows) {
    difference() {
        translate([-margin, -margin, 0])
            cube([size.x + 2 * margin, size.y + 2 * margin, base_thickness]);
        translate([frame_width - margin, frame_width - margin, -1])
            cube([size.x + 2 * (margin - frame_width),
                  size.y + 2 * (margin - frame_width), base_thickness + 2]);
    }
    for (y = rows)
        translate([-margin, y - frame_width / 2, 0])
            cube([size.x + 2 * margin, frame_width, base_thickness]);
}

// The bearing surfaces stay within the bare strips used by the case ribs.
module bearing(x, y, angle = 0) {
    translate([x, y, 0])
        rotate([0, 0, angle])
            translate([-0.9, -4, 0])
                cube([1.8, 8, seat_z]);
}

// A board lowers straight between the stops. The vertical faces are
// offset from the routed edges by edge_clearance.
module edge_stop(x, y, angle, length = 7) {
    translate([x, y, 0])
        rotate([0, 0, angle])
            translate([edge_clearance, -length / 2, 0])
                cube([stop_thickness, length, stop_height]);
}

// The cable runs across the top from the board. A small zip tie threads
// along Y under it. The roof bridges the 3.8 mm width of the tunnel.
module wire_anchor(y) {
    width = anchor_reach - margin + 1;
    left = -anchor_reach;
    difference() {
        translate([left, y - anchor_depth / 2, 0])
            cube([width, anchor_depth, anchor_height]);
        translate([left + (width - tie_slot_width) / 2,
                   y - anchor_depth / 2 - 1, anchor_height - 5])
            cube([tie_slot_width, anchor_depth + 2, tie_slot_height]);
    }
}

module tile_cradle() {
    rows = [25, 104];
    base_frame(tile_size, rows);
    for (y = rows) {
        for (x = [17.765, 80.508, 143.252]) bearing(x, y);
        edge_stop(0, y, 180);
        edge_stop(tile_size.x, y, 0);
    }
    // These stops meet straight sections of the two stepped edges.
    edge_stop(28, 0, -90);
    edge_stop(49, tile_size.y, 90);
    wire_anchor(41.77);  // W port J4
}

module hub_cradle() {
    rows = [19.025, 59.525];
    base_frame(hub_size, rows);
    for (y = rows) {
        for (x = [6, 33.3]) bearing(x, y, 90);
        edge_stop(0, y, 180);
        edge_stop(hub_size.x, y, 0);
    }
    // The narrow stop at Y=0 is between the two USB-C plug paths.
    edge_stop(19.35, 0, -90, 5);
    edge_stop(hub_size.x / 2, hub_size.y, 90);
    wire_anchor(29.695);  // link port J4
}

assert(part == "tile" || part == "hub", "Choose tile or hub");
translate([anchor_reach, margin, 0]) {
    if (part == "tile") tile_cradle();
    else hub_cradle();
}
