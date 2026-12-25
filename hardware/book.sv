// The order book of one stock, from ITCH messages. It takes one message at a
// time from a queue, nine cycles for most of them.
//
// - Orders are in a hash table of 2^SETS sets of WAYS entries. The index and the
//   tag together give back the whole order number, so there are no false matches.
//   An order whose set is full goes to a small stash, which is searched as well.
// - Shares are kept for 4,096 prices, one cent apart, from `base` up. Orders
//   outside are remembered but do not count towards the quote.
// - A two-step bitmap finds the next best price when the best one empties.
//
// After a reset it empties its memories, which takes 8,192 cycles or 2^SETS if that
// is more. Messages wait in the queue meanwhile.
//
// Anything it cannot represent sets `broken`, which stays set and must stop
// trading: a full stash, an unknown order, an order number of 2^36 or more, or a
// price between cents.
module book #(
    parameter int SETS = 12,  // log2
    parameter int WAYS = 4,
    parameter int STASH = 16
) (
    input  logic         clock,
    input  logic         reset,
    input  logic [15:0]  locate,
    input  logic [31:0]  base,  // in 1/10000 dollar

    input  logic         in_valid,
    input  logic [319:0] in_message,

    output logic         out_valid,  // a message for this stock is done
    output logic [47:0]  out_time,
    output logic [11:0]  bid,
    output logic [11:0]  ask,
    output logic [27:0]  bid_shares,  // 0 if there is no bid
    output logic [27:0]  ask_shares,
    output logic         broken
);
  // --- Queue of messages waiting for the book ---
  typedef struct packed {
    logic        add, remove, whole;  // remove: take shares off, or all if `whole`
    logic        side;                // 1 sells
    logic [47:0] at;
    logic [63:0] id;
    logic [63:0] new_id;              // the order to add
    logic [31:0] price;
    logic [31:0] shares;
  } task_t;

  function automatic logic [63:0] field(input logic [319:0] m, input int at, input int bytes);
    field = 0;
    for (int i = 0; i < bytes; i++) field = field << 8 | 64'(m[8 * (at + i) +: 8]);
  endfunction

  task_t parsed;
  logic  wanted;
  always_comb begin
    logic [7:0] kind;
    kind = in_message[7:0];
    parsed = '0;
    parsed.at = 48'(field(in_message, 5, 6));
    parsed.id = field(in_message, 11, 8);
    parsed.new_id = parsed.id;
    parsed.side = in_message[8 * 19 +: 8] == "S";
    parsed.shares = 32'(field(in_message, 19, 4));
    parsed.price = 32'(field(in_message, 32, 4));
    wanted = 1;
    case (kind)
      "A", "F": begin
        parsed.add = 1;
        parsed.shares = 32'(field(in_message, 20, 4));
      end
      "E", "C", "X": parsed.remove = 1;
      "D": begin
        parsed.remove = 1;
        parsed.whole = 1;
      end
      "U": begin
        parsed.add = 1;
        parsed.remove = 1;
        parsed.whole = 1;
        parsed.new_id = field(in_message, 19, 8);
        parsed.shares = 32'(field(in_message, 27, 4));
        parsed.price = 32'(field(in_message, 31, 4));
      end
      default: wanted = 0;
    endcase
    wanted = wanted && in_valid && 16'(field(in_message, 1, 2)) == locate;
  end

  // Trading opens and closes with bursts of thousands of messages, so it is long.
  localparam int QUEUE = 9;  // log2
  task_t queue[1 << QUEUE];
  logic [QUEUE:0] written, taken;
  task_t head;
  logic  waiting;
  always_ff @(posedge clock) begin
    if (wanted) queue[written[QUEUE-1:0]] <= parsed;
    // Both are two cycles behind `taken`, which is fine as every message takes more.
    head <= queue[taken[QUEUE-1:0]];
    waiting <= written != taken && !reset;
  end

  // --- Memories. The table takes two cycles from address to data, the levels one ---
  typedef struct packed {
    logic        used;
    logic [35-SETS:0] tag;
    logic        outside;  // of the price window
    logic        side;
    logic [11:0] level;
    logic [19:0] shares;
  } entry_t;
  localparam int ENTRY = $bits(entry_t);

  function automatic logic [SETS-1:0] set_of(input logic [35:0] id);
    set_of = id[SETS-1:0] ^ SETS'(id[35:SETS]);
  endfunction

  logic [SETS-1:0]  set_read, set_write;
  logic [WAYS-1:0]  way_write;
  entry_t           entry_write;
  logic [ENTRY-1:0] ways[WAYS];
  for (genvar w = 0; w < WAYS; w++) begin : way
    logic [ENTRY-1:0] memory[1 << SETS];
    logic [ENTRY-1:0] data, data_q;
    initial for (int i = 0; i < 1 << SETS; i++) memory[i] = '0;
    always_ff @(posedge clock) begin
      if (way_write[w]) memory[set_write] <= entry_write;
      data <= memory[set_read];
      data_q <= data;
    end
    assign ways[w] = data_q;
  end
  // The stash also needs the set, as it holds entries of any of them. An order
  // stays there until it goes, even if its set has room again.
  logic [ENTRY-1:0] stash[STASH];
  logic [SETS-1:0]  stash_set[STASH];
  logic [STASH-1:0] stash_used, stash_write;

  logic [27:0] levels[8192];  // sells in the upper half
  logic [12:0] level_at;
  logic [27:0] level_data, level_new;
  initial for (int i = 0; i < 8192; i++) levels[i] = '0;

  logic [63:0] in_use[128];  // one bit for each level
  logic [63:0] groups[2];    // one bit for each word of in_use
  initial for (int i = 0; i < 128; i++) in_use[i] = '0;

  // Finding the best level in a word of the bitmap: the lowest bit for sells, the
  // highest for buys. It takes three cycles: first the eights with a bit, then the
  // best eight, then the best bit in it.
  function automatic logic [2:0] first_of(input logic [7:0] bits);
    first_of = bits[3:0] != 0 ? {1'b0, bits[1:0] != 0 ? {1'b0, !bits[0]} : {1'b1, !bits[2]}}
                              : {1'b1, bits[5:4] != 0 ? {1'b0, !bits[4]} : {1'b1, !bits[6]}};
  endfunction
  function automatic logic [63:0] best_low(input logic [63:0] bits, input logic sells);
    for (int i = 0; i < 64; i++) best_low[i] = sells ? bits[i] : bits[63 - i];
  endfunction
  logic [63:0] scan;       // the word, best bit lowest
  logic        side_empty;
  logic        scan_group; // it is a word of `groups`
  logic [7:0]  some, eight_bits;
  logic [2:0]  eight;
  logic [5:0]  first;
  logic        side;
  assign first = {eight, first_of(eight_bits)} ^ {6{!side}};

  // --- One message, step by step ---
  typedef enum logic [4:0] {
    Clear, Take, Read, Wait, Look, Pick, Match, Settle, Store, Level, Update,
    Group, Word, Bits, Some, Eight, First, Fetch, Quote
  } step_t;
  step_t step;
  logic [(SETS > 13 ? SETS : 13) - 1:0] clearing;
  task_t now;
  logic        adding;     // a plain add, or the second half of a replace
  logic [19:0] amount;     // shares to add or remove
  logic [32:0] offset;     // price above `base`
  logic [11:0] cents;
  logic [18:0] back;       // cents * 100, which must be the offset again
  logic        again;      // the new order of a replace is still to come
  logic        in_window, off_grid;
  logic        hit, room, way_full;
  logic [WAYS-1:0]  way_hit, way_free;
  logic [STASH-1:0] stash_hit, stash_free;
  entry_t      found;
  logic [5:0]  group;
  logic [11:0] best[2];
  logic [27:0] best_shares[2];
  logic [63:0] word, word_old, word_new;  // of the bitmap
  logic        at_best, better, emptied;
  logic        others;     // the word has another level
  logic [35:0] id_now;

  assign bid = best[0];
  assign ask = best[1];
  assign bid_shares = best_shares[0];
  assign ask_shares = best_shares[1];

  always_comb begin
    word_new = word_old;
    word_new[level_at[5:0]] = !emptied;
  end

  always_ff @(posedge clock) begin
    if (step == Update || step == Clear) levels[level_at] <= level_new;
    level_data <= levels[level_at];
  end

  // offset / 100, exact for every offset in the window: first by 4, then by 25.
  logic [34:0] product;
  assign product = 35'(offset[18:2]) * 35'd167773;

  // Compare every entry of the set, and the stash, with the order number.
  logic [WAYS-1:0]  same, taken_way;
  logic [STASH-1:0] same_stash;
  entry_t           match;
  always_comb begin
    entry_t entry;
    for (int w = 0; w < WAYS; w++) begin
      entry = ways[w];
      taken_way[w] = entry.used;
      same[w] = entry.used && entry.tag == id_now[35:SETS];
    end
    for (int s = 0; s < STASH; s++) begin
      entry = stash[s];
      same_stash[s] = stash_used[s] && entry.tag == id_now[35:SETS] && stash_set[s] == set_write;
    end
    // One cycle later: the entry that was the same.
    match = '0;
    for (int w = 0; w < WAYS; w++) if (way_hit[w]) match = match | ways[w];
    for (int s = 0; s < STASH; s++) if (stash_hit[s]) match = match | stash[s];
  end

  always_ff @(posedge clock) begin
    out_valid <= 0;
    way_write <= 0;
    stash_write <= 0;
    for (int s = 0; s < STASH; s++) begin
      if (stash_write[s]) begin
        stash[s] <= entry_write;
        stash_set[s] <= set_write;
        stash_used[s] <= entry_write.used;
      end
    end

    case (step)
      Clear: begin
        in_use[level_at[12:6]] <= '0;
        level_at <= level_at + 1;
        set_write <= set_write + 1;  // the smaller memory is emptied more than once
        way_write <= '1;
        clearing <= clearing + 1;
        if (&clearing) step <= Take;
      end

      Take: if (waiting) begin
        now <= head;
        out_time <= head.at;
        taken <= taken + 1;
        adding <= !head.remove;
        offset <= {1'b0, head.price} - {1'b0, base};
        set_read <= set_of(head.remove ? head.id[35:0] : head.new_id[35:0]);
        step <= Read;
      end

      // The table is being read. Meanwhile the price is turned into cents.
      Read: begin
        in_window <= offset < 409_600;
        cents <= product[33:22];
        set_write <= set_read;
        id_now <= adding ? now.new_id[35:0] : now.id[35:0];
        step <= Wait;
      end
      Wait: begin
        back <= 19'(cents) * 19'd100;
        step <= Look;
      end

      Look: begin
        way_full <= &taken_way;
        off_grid <= offset[18:0] != back;
        way_hit <= same;
        stash_hit <= same_stash;
        way_free <= ~taken_way & (taken_way + 1'b1);  // the first free one
        stash_free <= ~stash_used & (stash_used + 1'b1);
        step <= Pick;
      end

      Pick: begin
        hit <= |way_hit || |stash_hit;
        room <= !way_full || |stash_free;
        found <= match;
        step <= Match;
      end

      Match: begin
        step <= Store;
        again <= !adding && now.add;
        set_read <= set_of(now.new_id[35:0]);  // in case this was a replace
        if (adding) begin
          side <= now.side;
          level_at <= {now.side, cents};
          amount <= now.shares[19:0];
          entry_write <= '{used: 1, tag: now.new_id[35:SETS], outside: !in_window,
                           side: now.side, level: cents, shares: now.shares[19:0]};
          way_write <= way_free;
          stash_write <= way_full ? stash_free : '0;
          if (hit || !room || now.shares[31:20] != 0 || now.shares == 0 ||
              now.new_id[63:36] != 0) broken <= 1;
          if (!in_window) begin
            out_valid <= 1;
            step <= Settle;
          end
        end else begin
          side <= found.side;
          now.side <= found.side;  // a replacement stays on its side
          level_at <= {found.side, found.level};
          amount <= now.whole ? found.shares : now.shares[19:0];
          entry_write <= found;
          entry_write.shares <= found.shares - now.shares[19:0];
          entry_write.used <= !(now.whole || now.shares == 32'(found.shares));
          way_write <= way_hit;
          stash_write <= stash_hit;
          if (!hit || now.id[63:36] != 0 || (!now.whole && now.shares > 32'(found.shares))) broken <= 1;
          if (!hit || found.outside) begin
            adding <= 1;
            out_valid <= !now.add;
            step <= Settle;
          end
        end
      end

      // The table is being written, so it cannot be read for the same order yet.
      Settle: step <= again ? Read : Take;

      Store: begin  // the level is being read
        if (adding && off_grid) broken <= 1;
        word <= in_use[level_at[12:6]];
        step <= Level;
      end

      Level: begin
        level_new <= adding ? level_data + 28'(amount) : level_data - 28'(amount);
        at_best <= level_at[11:0] == best[side];
        better <= adding && (best_shares[side] == 0 ||
                             (side ? level_at[11:0] < best[side] : level_at[11:0] > best[side]));
        emptied <= !adding && level_data == 28'(amount);
        word_old <= word;
        others <= (word & ~(64'd1 << level_at[5:0])) != 0;
        step <= Update;
      end

      Update: begin
        in_use[level_at[12:6]] <= word_new;
        groups[side][level_at[11:6]] <= others || !emptied;
        if (emptied && at_best) begin
          step <= Group;
        end else begin
          if (at_best || better) begin
            best[side] <= level_at[11:0];
            best_shares[side] <= level_new;
          end
          adding <= 1;
          out_valid <= adding || !now.add;
          step <= !adding && now.add ? Read : Take;
        end
      end

      // The best price emptied: find the next one.
      Group: begin
        side_empty <= groups[side] == 0;
        scan <= best_low(groups[side], side);
        scan_group <= 1;
        step <= Some;
      end
      Word: begin
        word <= in_use[{side, group}];
        step <= Bits;
      end
      Bits: begin
        scan <= best_low(word, side);
        scan_group <= 0;
        step <= Some;
      end
      Some: begin
        for (int i = 0; i < 8; i++) some[i] <= scan[8 * i +: 8] != 0;
        step <= Eight;
      end
      Eight: begin
        eight <= first_of(some);
        eight_bits <= scan[8 * first_of(some) +: 8];
        step <= First;
      end
      First: begin
        if (scan_group) group <= first;
        else level_at <= {side, group, first};
        step <= scan_group ? Word : Fetch;
      end
      Fetch: step <= Quote;
      default: begin  // Quote
        best[side] <= level_at[11:0];
        best_shares[side] <= side_empty ? 0 : level_data;
        adding <= 1;
        out_valid <= !now.add;
        step <= now.add ? Read : Take;
      end
    endcase

    if (wanted) begin
      written <= written + 1;
      if (written - taken == (QUEUE + 1)'(1 << QUEUE)) broken <= 1;
    end
    if (reset) begin
      step <= Clear;
      clearing <= 0;
      level_at <= 0;
      level_new <= 0;
      set_write <= 0;
      entry_write <= '0;
      way_write <= '1;
      stash_write <= '0;
      written <= 0;
      taken <= 0;
      broken <= 0;
      stash_used <= 0;
      best_shares[0] <= 0;
      best_shares[1] <= 0;
      groups[0] <= 0;
      groups[1] <= 0;
    end
  end
endmodule
