// tick_to_trade with registered pins, to find out how fast it runs on a real
// chip. The settings are shifted in one bit at a time before trading starts.
module chip #(
    parameter int SETS = 12,
    parameter int WAYS = 4
) (
    input  logic        clock,
    input  logic        reset,
    input  logic        kill,
    input  logic        setting,
    input  logic        setting_valid,
    input  logic        in_valid,
    input  logic        in_first,
    input  logic        in_last,
    input  logic [3:0]  in_count,
    input  logic [63:0] in_data,
    input  logic        report_valid,
    input  logic        report_filled,
    input  logic        report_side,
    input  logic [15:0] report_shares,
    output logic        order_valid,
    output logic        order_side,
    output logic [11:0] order_level,
    output logic [15:0] order_size,
    output logic        stopped
);
  logic [248:0] settings;
  logic [15:0]  locate, order_shares;
  logic [31:0]  base, max_position;
  logic [8:0]   threshold;
  logic [47:0]  pause, from, to;
  assign {locate, base, threshold, order_shares, max_position, pause, from, to} = settings;

  logic        reset_q, kill_q, valid_q, first_q, last_q, report_q, filled_q, side_q;
  logic [3:0]  count_q;
  logic [63:0] data_q;
  logic [15:0] shares_q;
  logic        valid, side, stop;
  logic [11:0] level;
  logic [15:0] size;
  always_ff @(posedge clock) begin
    if (setting_valid) settings <= {settings[247:0], setting};
    {reset_q, kill_q, valid_q, first_q, last_q, count_q, data_q} <=
        {reset, kill, in_valid, in_first, in_last, in_count, in_data};
    {report_q, filled_q, side_q, shares_q} <= {report_valid, report_filled, report_side, report_shares};
    {order_valid, order_side, order_level, order_size, stopped} <= {valid, side, level, size, stop};
  end

  tick_to_trade #(.SETS(SETS), .WAYS(WAYS)) core (
      .clock, .reset(reset_q), .kill(kill_q), .locate, .base, .threshold, .order_shares,
      .max_position, .pause, .from, .to, .in_valid(valid_q), .in_first(first_q), .in_last(last_q),
      .in_count(count_q), .in_data(data_q), .report_valid(report_q), .report_filled(filled_q),
      .report_side(side_q), .report_shares(shares_q), .book_valid(), .bid(), .ask(),
      .bid_shares(), .ask_shares(), .order_valid(valid), .order_side(side), .order_level(level),
      .order_size(size), .stopped(stop));
endmodule
