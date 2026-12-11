//! Command-line options, taken as Python's argparse takes them: `--name
//! value` or `--name=value`, and what is neither is a positional.

pub enum ArgError {
    /// `-h`, `--help`: the help was asked for.
    Help,
    /// What argparse would say after "error: ".
    Bad(String),
}

pub enum Arg {
    Option(String),
    Positional(String),
}

pub struct Args<'a> {
    args: &'a [String],
    at: usize,
    /// The value in `--name=value`, until it is taken.
    inline: Option<String>,
    /// After `--`, everything is a positional.
    only_positionals: bool,
}

impl<'a> Args<'a> {
    pub fn new(args: &'a [String]) -> Args<'a> {
        Args { args, at: 0, inline: None, only_positionals: false }
    }

    pub fn next(&mut self) -> Result<Option<Arg>, ArgError> {
        if let Some(value) = self.inline.take() {
            return Err(ArgError::Bad(format!("ignored explicit argument '{}'", value)));
        }
        let Some(arg) = self.args.get(self.at) else { return Ok(None) };
        self.at += 1;
        if self.only_positionals || !arg.starts_with('-') || arg == "-" {
            return Ok(Some(Arg::Positional(arg.clone())));
        }
        if arg == "--" {
            self.only_positionals = true;
            return self.next();
        }
        if arg == "-h" || arg == "--help" {
            return Err(ArgError::Help);
        }
        if let Some((name, value)) = arg.split_once('=') {
            if name.starts_with("--") {
                self.inline = Some(value.to_string());
                return Ok(Some(Arg::Option(name.to_string())));
            }
        }
        Ok(Some(Arg::Option(arg.clone())))
    }

    /// The value of the option that `next` just gave.
    pub fn value(&mut self, name: &str) -> Result<String, ArgError> {
        if let Some(value) = self.inline.take() {
            return Ok(value);
        }
        match self.args.get(self.at) {
            Some(value) if !value.starts_with('-') || is_negative(value) => {
                self.at += 1;
                Ok(value.clone())
            }
            _ => Err(ArgError::Bad(format!("argument {}: expected one argument", name))),
        }
    }

    pub fn int(&mut self, name: &str) -> Result<i64, ArgError> {
        let value = self.value(name)?;
        value
            .trim()
            .parse()
            .map_err(|_| ArgError::Bad(format!("argument {}: invalid int value: '{}'", name, value)))
    }

    pub fn float(&mut self, name: &str) -> Result<f64, ArgError> {
        let value = self.value(name)?;
        match value.trim().parse::<f64>() {
            Ok(x) => Ok(x),
            Err(_) => {
                Err(ArgError::Bad(format!("argument {}: invalid float value: '{}'", name, value)))
            }
        }
    }

    pub fn choice(&mut self, name: &str, choices: &[&str]) -> Result<String, ArgError> {
        let value = self.value(name)?;
        if choices.contains(&value.as_str()) {
            return Ok(value);
        }
        let quoted: Vec<String> = choices.iter().map(|c| format!("'{}'", c)).collect();
        Err(ArgError::Bad(format!(
            "argument {}: invalid choice: '{}' (choose from {})",
            name,
            value,
            quoted.join(", ")
        )))
    }
}

fn is_negative(value: &str) -> bool {
    value.len() > 1 && value[1..].chars().all(|c| c.is_ascii_digit() || c == '.')
}

pub fn unknown(arg: &str) -> ArgError {
    ArgError::Bad(format!("unrecognized arguments: {}", arg))
}
