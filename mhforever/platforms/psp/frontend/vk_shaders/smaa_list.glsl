// The pixels an edge was found at (smaa_edge.comp), for the dispatches that follow, which run once for each of them.
layout(std430, set = 0, binding = 2) buffer List {
    uint groups, one_y, one_z; // theirs
    uint count;
    uint at[]; // x, y << 16
} list;
