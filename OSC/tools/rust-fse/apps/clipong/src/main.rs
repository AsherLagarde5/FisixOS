#![no_std]
#![no_main]
//! CliPong for FisixOS, in Rust — built from the original Rust
//! CliPong in `builtin-tools/clipong/` (by Asher).
//!
//! The original used `std` + `crossterm` (raw mode, alternate
//! screen, terminal events). A .fse has none of that: no std,
//! no crossterm, no alternate screen. So this is the same game
//! with Fisix API calls instead, matching the original's rules
//! and the C port in `apps/clipong.c`:
//!   board 60x20, paddles 5 cells tall, first to 5
//!   ball starts centre, vx = +/-1.00, vy = 0.55
//!   paddle bounce: vx *= 1.04, vy = offset*0.25, clamped +/-1.40
//!   CPU paddle moves 1 cell per tick toward the ball
//!   W / Up = up 2, S / Down = down 2, Q / Esc = quit
//!   ball passing a paddle scores, ball resets to centre
//!   paddle clamp: 3 to 16
//! Real-time like the original: `poll_key()` every 10 ms,
//! tick the ball every 45 ms (5 polls), `sleep_ms()` between.
//! Build with `../build.sh clipong`.

use fisix::{Api, FisixApi};

const WIDTH: i32 = 60;
const HEIGHT: i32 = 20;
const PADDLE_HEIGHT: i32 = 4;
const WINNING_SCORE: u8 = 5;

/// core-only float rounding: f32::round lives in std, not core.
fn round_i32(x: f32) -> i32 {
    if x >= 0.0 { (x + 0.5) as i32 } else { (x - 0.5) as i32 }
}

struct Game {
    ball_x: f32,
    ball_y: f32,
    velocity_x: f32,
    velocity_y: f32,
    left_paddle: i32,
    right_paddle: i32,
    player_score: u8,
    cpu_score: u8,
}

impl Game {
    fn new() -> Self {
        Game {
            ball_x: (WIDTH / 2) as f32,
            ball_y: (HEIGHT / 2) as f32,
            velocity_x: 1.0,
            velocity_y: 0.55,
            left_paddle: HEIGHT / 2,
            right_paddle: HEIGHT / 2,
            player_score: 0,
            cpu_score: 0,
        }
    }

    fn clamp_paddle(p: i32) -> i32 {
        p.clamp(1 + PADDLE_HEIGHT / 2, HEIGHT - 2 - PADDLE_HEIGHT / 2)
    }

    fn reset_ball(&mut self, direction: f32) {
        self.ball_x = (WIDTH / 2) as f32;
        self.ball_y = (HEIGHT / 2) as f32;
        self.velocity_x = direction;
        self.velocity_y = 0.55;
    }

    fn bounce_from_paddle(&mut self, paddle: i32) {
        self.velocity_x = -self.velocity_x * 1.04;
        self.velocity_y = ((round_i32(self.ball_y) - paddle) as f32 * 0.25)
            .clamp(-1.4, 1.4);
    }

    fn update(&mut self) {
        self.ball_x += self.velocity_x;
        self.ball_y += self.velocity_y;
        if self.ball_y <= 1.0 || self.ball_y >= (HEIGHT - 2) as f32 {
            self.velocity_y = -self.velocity_y;
            self.ball_y = self.ball_y.clamp(1.0, (HEIGHT - 2) as f32);
        }
        let ball_row = round_i32(self.ball_y);
        let left_edge = 2.0f32;
        let right_edge = (WIDTH - 3) as f32;
        if self.velocity_x < 0.0
            && self.ball_x <= left_edge
            && (ball_row - self.left_paddle).abs() <= PADDLE_HEIGHT / 2
        {
            self.ball_x = left_edge;
            self.bounce_from_paddle(self.left_paddle);
        } else if self.velocity_x > 0.0
            && self.ball_x >= right_edge
            && (ball_row - self.right_paddle).abs() <= PADDLE_HEIGHT / 2
        {
            self.ball_x = right_edge;
            self.bounce_from_paddle(self.right_paddle);
        }
        if self.ball_x < 0.0 {
            self.cpu_score += 1;
            self.reset_ball(-1.0);
        } else if self.ball_x >= WIDTH as f32 {
            self.player_score += 1;
            self.reset_ball(1.0);
        }
        if self.right_paddle < ball_row {
            self.right_paddle += 1;
        } else if self.right_paddle > ball_row {
            self.right_paddle -= 1;
        }
        self.right_paddle = Self::clamp_paddle(self.right_paddle);
    }

    fn move_player(&mut self, direction: i32) {
        self.left_paddle = Self::clamp_paddle(self.left_paddle + direction);
    }

    fn draw(&self, api: &Api) {
        let ball_x = round_i32(self.ball_x);
        let ball_y = round_i32(self.ball_y);
        api.clear_screen();
        api.print(" CLI PONG    You ");
        api.print_u64(self.player_score as u64);
        api.print(" : ");
        api.print_u64(self.cpu_score as u64);
        api.print(" CPU    First to 5    W/S move | Q quit");
        api.newline();
        for y in 1..HEIGHT {
            let mut row = [b' '; 61];
            for x in 0..WIDTH {
                let mut c = b' ';
                if y == 1 || y == HEIGHT - 1 {
                    c = b'-';
                } else if x == WIDTH / 2 {
                    c = b'|';
                }
                if y > 1 && y < HEIGHT - 1 {
                    if x == 1 && (y - self.left_paddle).abs() <= 2 {
                        c = b'|';
                    }
                    if x == WIDTH - 2 && (y - self.right_paddle).abs() <= 2 {
                        c = b'|';
                    }
                    if x == ball_x && y == ball_y {
                        c = b'O';
                    }
                }
                row[x as usize] = c;
            }
            let s = core::str::from_utf8(&row[..WIDTH as usize]).unwrap_or("");
            api.print(s);
            api.newline();
        }
    }
}

#[no_mangle]
pub extern "C" fn fse_main(api: *const FisixApi) -> i32 {
    let api = unsafe { Api::new(api) };
    api.print("CliPong for FisixOS - Rust port of the original CliPong, real-time, first to 5");
    api.newline();
    let mut game = Game::new();
    let mut quit = false;
    let mut tick = 0;
    game.draw(&api);
    while !quit && game.player_score < WINNING_SCORE && game.cpu_score < WINNING_SCORE {
        let k = api.poll_key();
        if k >= 0 {
            match k {
                113 | 81 | 27 => quit = true, // q, Q, Esc
                119 | 87 => game.move_player(-2), // w, W
                115 | 83 => game.move_player(2), // s, S
                _ => {}
            }
        }
        api.sleep_ms(10);
        tick += 1;
        if tick >= 5 {
            tick = 0;
            game.update();
            game.draw(&api);
        }
    }
    if !quit {
        if game.player_score >= WINNING_SCORE {
            api.print("You win! Press any key to exit.");
        } else if game.cpu_score >= WINNING_SCORE {
            api.print("CPU wins! Press any key to exit.");
        } else {
            api.print("Quit.");
        }
        api.newline();
        let _ = api.read_key();
    }
    0
}
