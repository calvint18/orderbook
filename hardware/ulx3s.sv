// `board` on a ULX3S, an open board with a Lattice ECP5-85 chip. The serial port
// is the one behind the USB connector next to the chip's name, at 1,000,000 baud.
module ulx3s (
    input  logic       clk_25mhz,
    input  logic       ftdi_txd,  // from the computer
    output logic       ftdi_rxd,  // to the computer
    input  logic [1:1] btn,       // restarts
    output logic [7:0] led,
    output logic       wifi_gpio0
);
  logic clock, locked;
  pll pll (.clkin(clk_25mhz), .clkout0(clock), .locked(locked));
  assign wifi_gpio0 = 1;  // or the board's other processor takes over

  // Wait until the clock is steady. The button is not in step with the clock.
  logic [1:0]  hold;
  logic [15:0] count = 0;
  logic        reset = 1;
  always_ff @(posedge clock) begin
    hold <= {hold[0], btn[1] || !locked};
    count <= hold[1] ? 0 : &count ? count : count + 1;
    reset <= !(&count);
  end

  logic ready, stopped, traffic, traded;
  board #(.BIT(60)) board (
      .clock, .reset, .rx(ftdi_txd), .tx(ftdi_rxd), .ready, .stopped, .traffic, .traded);
  assign led = {stopped, 4'b0000, traded, traffic, ready};
endmodule
