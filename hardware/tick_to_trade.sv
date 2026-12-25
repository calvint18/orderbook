// From market data packets to orders, for one stock.
module tick_to_trade #(
    parameter int SETS = 12,
    parameter int WAYS = 4
) (
    input  logic        clock,
    input  logic        reset,
    input  logic        kill,

    input  logic [15:0] locate,
    input  logic [31:0] base,
    input  logic [8:0]  threshold,
    input  logic [15:0] order_shares,
    input  logic [31:0] max_position,
    input  logic [47:0] pause,
    input  logic [47:0] from,
    input  logic [47:0] to,

    input  logic        in_valid,
    input  logic        in_first,
    input  logic        in_last,
    input  logic [3:0]  in_count,
    input  logic [63:0] in_data,

    input  logic        report_valid,
    input  logic        report_filled,
    input  logic        report_side,
    input  logic [15:0] report_shares,

    output logic        book_valid,
    output logic [11:0] bid,
    output logic [11:0] ask,
    output logic [27:0] bid_shares,
    output logic [27:0] ask_shares,

    output logic        order_valid,
    output logic        order_side,
    output logic [11:0] order_level,  // cents above `base`
    output logic [15:0] order_size,
    output logic        stopped
);
  logic         message_valid, framer_broken, book_broken;
  logic [319:0] message;
  logic [47:0]  book_time;

  framer framer (
      .clock, .reset, .valid(in_valid), .first(in_first), .last(in_last), .count(in_count),
      .data(in_data), .out_valid(message_valid), .out_message(message), .broken(framer_broken));

  book #(.SETS(SETS), .WAYS(WAYS)) book (
      .clock, .reset, .locate, .base, .in_valid(message_valid), .in_message(message),
      .out_valid(book_valid), .out_time(book_time), .bid, .ask, .bid_shares, .ask_shares,
      .broken(book_broken));

  trader trader (
      .clock, .reset, .stop(kill || framer_broken || book_broken), .threshold, .order_shares,
      .max_position, .pause, .from, .to, .in_valid(book_valid), .in_time(book_time), .bid, .ask, .bid_shares,
      .ask_shares, .report_valid, .report_filled, .report_side, .report_shares,
      .out_valid(order_valid), .out_side(order_side), .out_level(order_level),
      .out_shares(order_size), .stopped);
endmodule
