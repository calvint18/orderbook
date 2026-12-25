// Finds the messages in MoldUDP64 packets, eight bytes a cycle, and lays out the
// fields that matter to an order book. Messages follow each other without any
// alignment, so one can end and the next begin in the same cycle.
//
// Lane 0 (data[7:0]) is the first byte on the wire. `count` is the number of
// valid bytes, 8 except in the last cycle of a packet.
module framer (
    input  logic        clock,
    input  logic        reset,
    input  logic        valid,
    input  logic        first,
    input  logic        last,
    input  logic [3:0]  count,
    input  logic [63:0] data,

    output logic         out_valid,
    output logic [319:0] out_message,  // byte 0 in bits 7:0
    output logic         broken        // lost packets or bad lengths; stays set
);
  localparam int kBytes = 40;

  logic [7:0] lane[8];
  logic [7:0] held[kBytes];
  logic [7:0] merged[kBytes];
  logic [1:0] header;      // which cycle of the 20-byte packet header comes next
  logic       active;      // between the first message and the end of the packet
  logic [6:0] position;    // bytes of this message so far, with its 2-byte length
  logic       half;        // only the first byte of its length has arrived
  logic [6:0] left_from[8];  // what is left if its length starts in this lane
  logic       known;       // its length has arrived
  logic [6:0] left;        // ... and this many bytes of it are still to come
  logic [7:0] length_high;
  logic [63:0] sequence_next;
  logic [47:0] sequence_high;
  logic        started;    // a packet has been seen, so sequence_next means something

  logic       ends;
  logic [3:0] start;       // lane where the next message starts
  logic       opens;       // ... and whether one does
  logic [7:0] length_low;
  logic       length_done;
  logic [15:0] length;
  logic [15:0] messages;
  logic [63:0] sequence_now;
  logic        length_check, sequence_check;
  logic [15:0] length_new;
  logic [63:0] sequence_got, sequence_wanted;

  always_comb begin
    for (int k = 0; k < 8; k++) lane[k] = data[8 * k +: 8];
    messages = {lane[2], lane[3]};
    sequence_now = {sequence_high, lane[0], lane[1]};

    ends = active && known && left <= 7'(count);
    start = left[3:0];
    opens = ends && start < count;
    if (header == 2) begin
      start = 4;
      opens = count > 4 && messages != 0 && messages != 16'hFFFF;
    end

    for (int k = 0; k < 8; k++) left_from[k] = lane[3'(k + 1)][6:0] + 7'(k) - 7'd6;

    // The bytes so far, with this cycle's put in place.
    for (int i = 0; i < kBytes; i++) begin
      logic [6:0] from;
      from = 7'(i + 2) - position;
      merged[i] = from < 8 ? lane[from[2:0]] : held[i];
    end

    // The second byte of a length can arrive with the first, or a cycle later.
    length_done = 0;
    length_low = 0;
    length = 0;
    if (opens) begin
      length_done = start < 7;
      length_low = lane[3'(start + 4'd1)];
      length = {lane[start[2:0]], length_low};
    end else if (active && !ends && position < 2) begin
      length_done = 1;
      length = position == 0 ? {lane[0], lane[1]} : {length_high, lane[0]};
    end
  end

  always_ff @(posedge clock) begin
    // The checks run a cycle later, still well before the message is used.
    out_valid <= 0;
    length_check <= valid && length_done;
    sequence_check <= 0;
    if (length_check && (length_new < 12 || length_new > 80)) broken <= 1;
    if (sequence_check && sequence_got != sequence_wanted) broken <= 1;
    if (valid) begin
      half <= opens && start == 7;
      if (first) header <= 1;
      else if (header == 1) header <= 2;
      else header <= 0;

      if (!first && header == 1) begin
        sequence_high <= {lane[2], lane[3], lane[4], lane[5], lane[6], lane[7]};
      end
      if (header == 2) begin
        sequence_check <= started;
        sequence_wanted <= sequence_next;
        sequence_got <= sequence_now;
        started <= 1;
        sequence_next <= sequence_now + (messages == 16'hFFFF ? 64'd0 : 64'(messages));
      end

      if (ends) begin
        out_valid <= 1;
        for (int i = 0; i < kBytes; i++) out_message[8 * i +: 8] <= merged[i];
      end
      if (opens) begin
        for (int i = 0; i < 6; i++) if (4'(i + 2) + start < 8) held[i] <= lane[3'(4'(i + 2) + start)];
        length_high <= lane[start[2:0]];
        position <= 7'd8 - 7'(start);
        active <= 1;
      end else if (ends) begin
        position <= 0;  // the next message starts with the next cycle
      end else if (active) begin
        for (int i = 0; i < kBytes; i++) held[i] <= merged[i];
        if (position < 100) position <= position + 8;
      end
      if (length_done) begin
        known <= 1;
        left <= opens ? left_from[start[2:0]] : half ? lane[0][6:0] - 7'd7 : left_from[0];
        length_new <= length;
      end else if (opens || ends) begin
        known <= 0;
      end else begin
        left <= left - 7'd8;
      end
      if (last) begin
        active <= 0;
        header <= 0;
        // A message was cut off.
        if (active && !ends && position != 0) broken <= 1;
        if (opens) broken <= 1;
      end
    end
    if (reset) begin
      header <= 0;
      active <= 0;
      known <= 0;
      half <= 0;
      position <= 0;
      started <= 0;
      broken <= 0;
      length_check <= 0;
      sequence_check <= 0;
    end
  end
endmodule
