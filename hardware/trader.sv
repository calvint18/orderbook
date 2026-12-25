// Decides and checks risk, four cycles after the book changes.
//
// It buys at the ask when the best bid has far more shares than the best ask and
// the spread is one cent, and sells the other way round. That is the strongest
// signal of the software model, in a form that needs no division:
//   (bid - ask) * 256 > threshold * (bid + ask)
module trader (
    input  logic        clock,
    input  logic        reset,
    input  logic        stop,       // from outside, or because a part is broken
    input  logic [8:0]  threshold,  // out of 256
    input  logic [15:0] order_shares,
    input  logic [31:0] max_position,
    input  logic [47:0] pause,      // ns between orders
    input  logic [47:0] from,       // trade from this time of day, in ns
    input  logic [47:0] to,         // ... until before this one

    input  logic        in_valid,
    input  logic [47:0] in_time,
    input  logic [11:0] bid,
    input  logic [11:0] ask,
    input  logic [27:0] bid_shares,
    input  logic [27:0] ask_shares,

    // What became of earlier orders: these shares traded, or never will.
    input  logic        report_valid,
    input  logic        report_filled,
    input  logic        report_side,
    input  logic [15:0] report_shares,

    output logic        out_valid,
    output logic        out_side,   // 1 sells
    output logic [11:0] out_level,
    output logic [15:0] out_shares,
    output logic        stopped     // stays set
);
  logic signed [32:0] position;
  logic [31:0] open[2];
  logic [47:0] quiet_until;

  // Step 1: sizes and conditions that do not depend on the signal.
  logic        v1, narrow1, ready1;
  logic [28:0] sum1;
  logic signed [28:0] difference1;
  logic [11:0] bid1, ask1;
  logic [47:0] time1;
  // Step 2: the multiplication, and whether each side has room.
  logic        v2, room_buy2, room_sell2, sell2;
  logic [37:0] needed2;
  logic [36:0] have2;
  logic [11:0] bid2, ask2;
  logic [47:0] quiet2;
  // Step 3: the comparison.
  logic        v3, sell3;
  logic [11:0] bid3, ask3;
  logic [47:0] quiet3;

  logic signed [34:0] most, least, limit, size;
  always_comb begin
    limit = 35'(max_position);
    size = 35'(order_shares);
    most = 35'(position) + 35'(open[0]) + size;
    least = 35'(position) - 35'(open[1]) - size;
  end

  logic fire;
  assign fire = v3 && !stopped && !stop;

  always_ff @(posedge clock) begin
    v1 <= in_valid;
    sum1 <= 29'(bid_shares) + 29'(ask_shares);
    difference1 <= $signed({1'b0, bid_shares}) - $signed({1'b0, ask_shares});
    narrow1 <= bid_shares != 0 && ask_shares != 0 && ask == bid + 1;
    ready1 <= in_time >= quiet_until && in_time >= from && in_time < to;
    bid1 <= bid;
    ask1 <= ask;
    time1 <= in_time;

    v2 <= v1 && narrow1 && ready1;
    needed2 <= 38'(sum1) * 38'(threshold);
    sell2 <= difference1 < 0;
    have2 <= {29'(difference1 < 0 ? -difference1 : difference1), 8'd0};
    room_buy2 <= most <= limit;
    room_sell2 <= least >= -limit;
    bid2 <= bid1;
    ask2 <= ask1;
    quiet2 <= time1 + pause;

    v3 <= v2 && 38'(have2) > needed2 && (sell2 ? room_sell2 : room_buy2);
    sell3 <= sell2;
    bid3 <= bid2;
    ask3 <= ask2;
    quiet3 <= quiet2;

    out_valid <= fire;
    out_side <= sell3;
    out_level <= sell3 ? bid3 : ask3;
    out_shares <= order_shares;
    if (fire) quiet_until <= quiet3;

    for (int s = 0; s < 2; s++) begin
      open[s] <= open[s] + (fire && sell3 == s[0] ? 32'(order_shares) : 32'd0)
                         - (report_valid && report_side == s[0] ? 32'(report_shares) : 32'd0);
    end
    if (report_valid && report_filled) begin
      position <= report_side ? position - 33'(report_shares) : position + 33'(report_shares);
    end
    if (stop) stopped <= 1;
    if (reset) begin
      v1 <= 0;
      v2 <= 0;
      v3 <= 0;
      out_valid <= 0;
      position <= 0;
      open[0] <= 0;
      open[1] <= 0;
      quiet_until <= 0;
      stopped <= 0;
    end
  end
endmodule
