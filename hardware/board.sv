// Runs tick_to_trade on a board that a computer talks to over a serial port.
// The computer sends frames, and gets one or more answers to each:
//
//   A5  kind  length (2 bytes)  payload  check
//     C  settings, 32 bytes: resets everything and starts with an empty book
//     P  a market data packet, at most 2,040 bytes
//     R  what became of an order: flags (bit 0 sells, bit 1 filled), shares (2)
//     S  stops trading until new settings come
//   5A  kind  15 bytes  check
//     O  an order: side, level (2), shares (2), cycles since the packet's last byte (2)
//     the kind of the frame: it is done. Flags (bit 0 stopped, bit 1 lost an order),
//        bid (2), ask (2), bid shares (4), ask shares (4), 0 (2)
//     ?  the frame was damaged and nothing was done
//
// Numbers have the high byte first. `check` is a CRC-8 of everything after the
// first byte. The computer waits for the answer before it sends the next frame.
//
// A packet is collected first and then enters the design at full speed, eight
// bytes a cycle. So the cycles are the same as behind a fast network port.
module board #(
    parameter int SETS = 12,
    parameter int WAYS = 4,
    parameter int BIT = 60  // clock cycles for each bit on the serial line
) (
    input  logic clock,
    input  logic reset,
    input  logic rx,
    output logic tx,
    output logic ready,    // has settings and is not stopped
    output logic stopped,
    output logic traffic,  // changes with every frame
    output logic traded    // changes with every order
);
  function automatic logic [7:0] crc(input logic [7:0] so_far, input logic [7:0] value);
    crc = so_far ^ value;
    for (int i = 0; i < 8; i++) crc = crc[7] ? {crc[6:0], 1'b0} ^ 8'h07 : {crc[6:0], 1'b0};
  endfunction

  // --- Bytes in ---
  logic [2:0]  line;  // the first two only bring the signal into this clock
  logic [15:0] rx_wait;
  logic [3:0]  rx_bits;
  logic [7:0]  rx_byte;
  logic        rx_valid;
  always_ff @(posedge clock) begin
    line <= {line[1:0], rx};
    rx_valid <= 0;
    if (reset) begin
      rx_bits <= 0;
      line <= '1;
    end else if (rx_bits == 0) begin
      if (line[2] && !line[1]) begin
        rx_bits <= 10;
        rx_wait <= 16'(BIT / 2 - 1);  // to the middle of the start bit
      end
    end else if (rx_wait != 0) begin
      rx_wait <= rx_wait - 1;
    end else begin
      rx_wait <= 16'(BIT - 1);
      rx_bits <= rx_bits - 1;
      if (rx_bits == 10 && line[1]) rx_bits <= 0;  // only a spike
      else if (rx_bits == 1) rx_valid <= line[1];
      else if (rx_bits != 10) rx_byte <= {line[1], rx_byte[7:1]};
    end
  end

  // --- Frames in ---
  typedef enum logic [3:0] {
    Start, Kind, High, Low, Body, Check, Act, Fetch, Play, Settle, Answer, Sending
  } step_t;
  step_t        step;
  logic [7:0]   kind, check;
  logic [15:0]  length, at;
  logic [17:0]  silence;
  logic [255:0] tail;  // the last 32 bytes of the payload
  logic [63:0]  word;
  logic [63:0]  buffer[256];
  logic [63:0]  buffer_data;
  logic [7:0]   buffer_at;
  logic         word_done;
  logic [7:0]   word_at;
  always_ff @(posedge clock) begin
    if (word_done) buffer[word_at] <= word;
    buffer_data <= buffer[buffer_at];
  end

  // --- The design ---
  logic [248:0] settings;
  logic         core_reset, kill, configured;
  logic         in_valid, in_first, in_last;
  logic [3:0]   in_count;
  logic [63:0]  in_data;
  logic         report_valid;
  logic         book_valid, order_valid, order_side;
  logic [11:0]  bid, ask, order_level;
  logic [27:0]  bid_shares, ask_shares;
  logic [15:0]  order_size;
  logic [15:0]  locate, order_shares;
  logic [31:0]  base, max_position;
  logic [8:0]   threshold;
  logic [47:0]  pause, from, to;
  assign {locate, base, threshold, order_shares, max_position, pause, from, to} = settings;

  tick_to_trade #(.SETS(SETS), .WAYS(WAYS)) core (
      .clock, .reset(core_reset), .kill, .locate, .base, .threshold, .order_shares, .max_position,
      .pause, .from, .to, .in_valid, .in_first, .in_last, .in_count, .in_data, .report_valid,
      .report_filled(tail[17]), .report_side(tail[16]), .report_shares(tail[15:0]), .book_valid,
      .bid, .ask, .bid_shares, .ask_shares, .order_valid, .order_side, .order_level, .order_size,
      .stopped);
  assign ready = configured && !stopped;

  // Orders wait here until the packet is done.
  logic [44:0] orders[64];
  logic [44:0] order_data;
  logic [6:0]  orders_in, orders_out;
  logic        lost;
  logic [15:0] cycles;  // since the last byte of the packet
  always_ff @(posedge clock) begin
    if (order_valid) orders[orders_in[5:0]] <= {order_side, order_level, order_size, cycles};
    order_data <= orders[orders_out[5:0]];
  end

  // --- Bytes out ---
  logic [135:0] answer;  // 5A is sent first, and the check last
  logic [4:0]   answer_left;
  logic [7:0]   answer_check;
  logic [8:0]   tx_bits;
  logic [3:0]   tx_left;
  logic [15:0]  tx_wait;
  logic         answer_start, last_answer;
  assign tx = tx_left == 0 || tx_bits[0];

  logic [15:0] settle;
  always_ff @(posedge clock) begin
    word_done <= 0;
    core_reset <= 0;
    in_valid <= 0;
    report_valid <= 0;
    answer_start <= 0;

    if (in_valid && in_last) cycles <= 1;
    else if (in_valid) cycles <= 0;
    else if (cycles != 0 && !(&cycles)) cycles <= cycles + 1;
    if (order_valid) begin
      orders_in <= orders_in + 1;
      traded <= !traded;
      if (orders_in - orders_out == 64) lost <= 1;
    end

    silence <= rx_valid ? 0 : silence + 1;
    if (rx_valid) begin
      check <= crc(check, rx_byte);
      case (step)
        Start: if (rx_byte == 8'hA5) begin
          step <= Kind;
          check <= 0;
          at <= 0;
        end
        Kind: begin
          kind <= rx_byte;
          step <= High;
        end
        High: begin
          length[15:8] <= rx_byte;
          step <= Low;
        end
        Low: begin
          length[7:0] <= rx_byte;
          step <= {length[15:8], rx_byte} == 0 ? Check : Body;
        end
        Body: begin
          tail <= {tail[247:0], rx_byte};
          word[8 * at[2:0] +: 8] <= rx_byte;
          word_at <= at[10:3];
          word_done <= at[2:0] == 7 || at + 1 == length;
          at <= at + 1;
          if (at + 1 == length) step <= Check;
        end
        Check: begin
          step <= Act;
          if (rx_byte != check) kind <= "?";
        end
        default: ;
      endcase
    end else if (&silence && step <= Check) begin
      step <= Start;  // the rest of the frame got lost
    end

    settle <= settle - 1;
    case (step)
      Act: begin
        traffic <= !traffic;
        at <= 0;
        buffer_at <= 0;
        settle <= 255;
        step <= Settle;
        case (kind)
          "C": if (length == 32) begin
            settings <= tail[248:0];
            core_reset <= 1;
            kill <= 0;
            configured <= 1;
            lost <= 0;
            settle <= '1;  // the book needs up to 32,768 cycles to empty its memories
          end else kind <= "?";
          "P": if (configured && length != 0 && length <= 2040) step <= Fetch;
               else kind <= "?";
          "R": if (length == 3) report_valid <= 1;
               else kind <= "?";
          "S": kill <= 1;
          default: kind <= "?";
        endcase
      end
      Fetch: begin  // the first word is being read
        buffer_at <= 1;
        step <= Play;
      end
      Play: begin
        in_valid <= 1;
        in_first <= at == 0;
        in_last <= at + 8 >= length;
        in_count <= at + 8 >= length ? 4'(length - at) : 4'd8;
        in_data <= buffer_data;
        at <= at + 8;
        buffer_at <= buffer_at + 1;
        settle <= 255;
        if (at + 8 >= length) step <= Settle;
      end
      Settle: begin  // done when nothing came out for a while
        if (book_valid || order_valid) settle <= 255;
        else if (settle == 0) step <= Answer;
      end
      Answer: begin
        answer_start <= 1;
        step <= Sending;
        last_answer <= orders_in == orders_out;
        if (orders_in != orders_out) begin
          answer <= {8'h5A, 8'("O"), 7'd0, order_data[44], 4'd0, order_data[43:32], order_data[31:0], 64'd0};
          orders_out <= orders_out + 1;
        end else begin
          answer <= {8'h5A, kind, 6'd0, lost, stopped, 4'd0, bid, 4'd0, ask, 4'd0, bid_shares,
                     4'd0, ask_shares, 16'd0};
        end
      end
      Sending: if (!answer_start && answer_left == 0 && tx_left == 0) step <= last_answer ? Start : Answer;
      default: ;
    endcase

    if (tx_left != 0) begin
      tx_wait <= tx_wait - 1;
      if (tx_wait == 0) begin
        tx_wait <= 16'(BIT - 1);
        tx_bits <= {1'b1, tx_bits[8:1]};
        tx_left <= tx_left - 1;
      end
    end else if (answer_left != 0) begin
      tx_bits <= {answer_left == 1 ? answer_check : answer[135:128], 1'b0};
      answer <= answer << 8;
      answer_check <= answer_left == 18 ? 0 : crc(answer_check, answer[135:128]);
      answer_left <= answer_left - 1;
      tx_left <= 10;
      tx_wait <= 16'(BIT - 1);
    end
    if (answer_start) answer_left <= 18;

    if (reset) begin
      step <= Start;
      core_reset <= 1;
      configured <= 0;
      kill <= 1;
      lost <= 0;
      orders_in <= 0;
      orders_out <= 0;
      answer_left <= 0;
      tx_left <= 0;
      traffic <= 0;
      traded <= 0;
      cycles <= 0;
      silence <= 0;
    end
  end
endmodule
